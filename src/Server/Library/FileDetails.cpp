// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Library/FileDetails.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <ranges>
#include <string_view>
#include <vector>

#include "Common/TrackPart.h"
#include "Common/AudioFormat.h"
#include "Common/platform/Files.h"
#include "Common/platform/Paths.h"
#include "Server/Library/LibraryScanner.h"
#include "Server/Library/LibraryViews.h"

namespace camel::server {

namespace {

using Strings = std::vector<std::string>;

// As the scanner reads the stream, by the same code.
audio::AudioFormat readStream(FileDetails& details, const std::filesystem::path& path) {
    const auto stream = readLibraryStream(path);
    const auto format = stream.format;
    const auto& info = stream.info;
    details.format = audio::formatName(format);
    details.sampleRate = info.sampleRate;
    details.bitsPerSample = audio::isLossy(format) ? 0 : info.bitsPerSample; // a lossy stream has no source depth
    details.channels = info.channels;
    details.frames = info.totalFrames;
    details.lengthMs = info.sampleRate ? info.totalFrames * 1000 / info.sampleRate : 0;
    return format;
}

// What the library shows for a field, compared as the library reads it.
enum class Kind : uint8_t { Text, List, Number, Year, Gain, Peak };

struct LibraryValue {
    Kind kind = Kind::Text;
    Strings texts;
    int64_t number = 0;
    std::optional<double> real;
};

struct LibraryRow {
    int64_t file = 0;
    std::map<std::string, LibraryValue> fields; // by property name
    std::string format;
    uint32_t sampleRate = 0, bitsPerSample = 0, channels = 0;
    uint64_t frames = 0;
    std::optional<double> analysis[4];
};

std::optional<double> realOf(const sqlite::Statement& row, int column) {
    return row.isNull(column) ? std::nullopt : std::optional(row.real(column));
}

std::optional<int64_t> libraryFile(sqlite::Database& db, const std::string& pathUtf8) {
    auto find = db.prepare("SELECT id FROM files WHERE path=? AND kind='audio' ORDER BY available DESC LIMIT 1");
    const std::filesystem::path given = pathFromUtf8(pathUtf8);
    if (find.bind(1, utf8Of(spelledLibraryPath(given))).step()) return find.integer(0);
    try {
        find.reset();
        if (find.bind(1, utf8Of(canonicalLibraryPath(given))).step()) return find.integer(0);
    } catch (const std::exception&) { // the file is not there to resolve
    }
    return std::nullopt;
}

std::optional<LibraryRow> libraryRow(sqlite::Database& db, int64_t file) {
    auto row = db.prepare("SELECT id,title,album,album_artist,title_sort_tag,album_sort_tag,artist_sort_tag,year,"
                          "track_number,track_total,disc_number,disc_total,rg_track_gain,rg_track_peak,rg_album_gain,"
                          "rg_album_peak,rg_analysis_gain,rg_analysis_peak,rg_analysis_album_gain,rg_analysis_album_peak,"
                          "coalesce(format,''),sample_rate,bits_per_sample,channels,total_frames FROM tracks WHERE file_id=?");
    if (!row.bind(1, file).step()) return std::nullopt;
    LibraryRow out;
    out.file = file;
    int column = 1;
    for (const char* field : {"TITLE", "ALBUM", "ALBUMARTIST", "TITLESORT", "ALBUMSORT", "ARTISTSORT"}) {
        out.fields[field] = {Kind::Text, {row.isNull(column) ? std::string{} : row.text(column)}, 0, {}};
        ++column;
    }
    out.fields["DATE"] = {Kind::Year, {}, row.integer(column++), {}};
    for (const char* field : {"TRACKNUMBER", "TRACKTOTAL", "DISCNUMBER", "DISCTOTAL"})
        out.fields[field] = {Kind::Number, {}, row.integer(column++), {}};
    for (const char* field :
         {"REPLAYGAIN_TRACK_GAIN", "REPLAYGAIN_TRACK_PEAK", "REPLAYGAIN_ALBUM_GAIN", "REPLAYGAIN_ALBUM_PEAK"}) {
        out.fields[field] = {std::string_view(field).ends_with("GAIN") ? Kind::Gain : Kind::Peak, {}, 0, realOf(row, column)};
        ++column;
    }
    for (auto& analysis : out.analysis) analysis = realOf(row, column++);
    out.format = row.text(column++);
    out.sampleRate = uint32_t(row.integer(column++));
    out.bitsPerSample = uint32_t(row.integer(column++));
    out.channels = uint32_t(row.integer(column++));
    out.frames = uint64_t(row.integer(column));
    const int64_t track = row.integer(0);
    out.fields["ARTIST"].kind = out.fields["COMPOSER"].kind = out.fields["GENRE"].kind = Kind::List;
    auto credits = db.prepare("SELECT upper(field),position,value FROM track_tags WHERE track_id=? UNION ALL "
                              "SELECT upper(field),position,value FROM track_values WHERE track_id=? AND field='genre' "
                              "ORDER BY 1,2");
    credits.bind(1, track).bind(2, track);
    while (credits.step()) out.fields[credits.text(0)].texts.push_back(credits.text(2));
    return out;
}

int64_t leadingNumber(const std::string& text) {
    int64_t value = 0;
    const auto start = text.find_first_not_of(" \t");
    if (start == std::string::npos) return 0;
    const auto parsed = std::from_chars(text.data() + start, text.data() + text.size(), value);
    return parsed.ec == std::errc{} ? std::max<int64_t>(0, value) : 0;
}

std::string shown(const LibraryValue& value) {
    char text[32];
    switch (value.kind) {
    case Kind::Text:
    case Kind::List: {
        std::string out;
        for (const auto& item : value.texts) out += (out.empty() ? "" : "; ") + item;
        return out;
    }
    case Kind::Number:
    case Kind::Year:
        return value.number ? std::to_string(value.number) : std::string{};
    case Kind::Gain:
        if (!value.real) return {};
        snprintf(text, sizeof(text), "%.2f dB", *value.real);
        return text;
    case Kind::Peak:
        if (!value.real) return {};
        snprintf(text, sizeof(text), "%.6f", *value.real);
        return text;
    }
    return {};
}

bool sameAs(const LibraryValue& library, const Strings& values) {
    const std::string& first = values.front();
    switch (library.kind) {
    case Kind::Text:
        return first == library.texts.front();
    case Kind::List: {
        Strings given;
        std::ranges::copy_if(values, std::back_inserter(given), [](const std::string& v) { return !v.empty(); });
        return given == library.texts;
    }
    case Kind::Number:
        return leadingNumber(first) == library.number;
    case Kind::Year: {
        int64_t year = leadingNumber(first);
        while (year > 9999) year /= 10;
        return year == library.number;
    }
    case Kind::Gain:
    case Kind::Peak: {
        char* end = nullptr;
        const double value = std::strtod(first.c_str(), &end);
        if (end == first.c_str()) return !library.real;
        return library.real && std::abs(value - *library.real) < (library.kind == Kind::Gain ? 0.005 : 0.0000005);
    }
    }
    return true;
}

void markDifferences(std::vector<FileTagSection>& sections, const LibraryRow& row) {
    for (auto& section : sections)
        for (auto& tag : section.tags)
            if (const auto library = row.fields.find(tag.field);
                library != row.fields.end() && !sameAs(library->second, tag.values))
                tag.library = shown(library->second);
}

std::vector<FileTag> libraryFields(const LibraryRow& row) {
    std::vector<FileTag> out;
    for (const char* field : {"TITLE", "ARTIST", "ALBUM", "ALBUMARTIST", "COMPOSER", "GENRE", "DATE", "TRACKNUMBER", "TRACKTOTAL",
                              "DISCNUMBER", "DISCTOTAL"}) {
        const auto& value = row.fields.at(field);
        Strings values = value.kind == Kind::List ? value.texts : Strings{shown(value)};
        std::erase_if(values, [](const std::string& v) { return v.empty(); });
        if (!values.empty()) out.push_back({field, field, std::move(values), std::nullopt});
    }
    return out;
}

} // namespace

FileDetails readFileDetails(const std::string& pathUtf8, sqlite::Database* db) {
    FileDetails details;
    const bool part = trackPart(pathFromUtf8(pathUtf8)).has_value();
    const std::filesystem::path path = audioFileOf(pathFromUtf8(pathUtf8));
    std::optional<LibraryRow> row;
    if (db)
        if (const auto file = libraryFile(*db, pathUtf8)) {
            row = libraryRow(*db, *file);
            details.inLibrary = row.has_value();
            details.path = libraryStoredPath(*db, *file).value_or("");
        }
    if (details.path.empty()) details.path = libraryDisplayPath(pathUtf8);
    if (part) details.path = utf8Of(audioFileOf(pathFromUtf8(details.path)));
    std::error_code error;
    details.folderPresent = std::filesystem::is_directory(path.parent_path(), error);
    const auto file = platform::sizeAndTimeOf(path);
    if (file.error) {
        const bool gone = platform::meansMissing(file.error);
        details.problem = gone ? FileDetails::Problem::Missing : FileDetails::Problem::Unreadable;
        details.reason = gone ? std::string{} : platform::systemMessage(file.error);
    } else {
        details.size = file.size;
        details.modified = file.modifiedUnixSeconds;
        try {
            uint64_t sounding = *details.size;
            if (auto read = readFileTags(path, readStream(details, path), false)) {
                details.sections = std::move(read->sections);
                const auto& tags = read->properties;
                details.trackGain = libraryGain(tags, "REPLAYGAIN_TRACK_GAIN");
                details.trackPeak = libraryGain(tags, "REPLAYGAIN_TRACK_PEAK");
                details.albumGain = libraryGain(tags, "REPLAYGAIN_ALBUM_GAIN");
                details.albumPeak = libraryGain(tags, "REPLAYGAIN_ALBUM_PEAK");
                if (read->audioBytes) sounding = std::min(sounding, read->audioBytes);
            }
            if (details.lengthMs) details.bitrateKbps = uint32_t((sounding * 8 + details.lengthMs / 2) / details.lengthMs);
        } catch (const std::exception& e) {
            if (const auto* known = dynamic_cast<const audio::Error*>(&e))
                details.cause = known->code() == audio::ErrorCode::UnsupportedStream ? FileDetails::Cause::Unsupported
                                : known->code() == audio::ErrorCode::DecodeFailed    ? FileDetails::Cause::Damaged
                                                                                     : FileDetails::Cause::Unopened;
            details.problem = FileDetails::Problem::Unreadable;
            details.reason = e.what();
            details.sections.clear();
        }
    }
    if (!row) return details;
    details.analysisTrackGain = row->analysis[0];
    details.analysisTrackPeak = row->analysis[1];
    details.analysisAlbumGain = row->analysis[2];
    details.analysisAlbumPeak = row->analysis[3];
    if (details.problem == FileDetails::Problem::None && !part) {
        markDifferences(details.sections, *row);
        return details;
    }
    details.library = libraryFields(*row);
    details.sampleRate = row->sampleRate;
    details.bitsPerSample = row->bitsPerSample;
    if (audio::AudioFormat format{}; audio::formatFromId(row->format, format)) {
        details.format = audio::formatName(format);
        if (audio::isLossy(format)) details.bitsPerSample = 0;
    }
    details.channels = row->channels;
    details.frames = row->frames;
    details.lengthMs = row->sampleRate ? row->frames * 1000 / row->sampleRate : 0;
    details.trackGain = row->fields.at("REPLAYGAIN_TRACK_GAIN").real;
    details.trackPeak = row->fields.at("REPLAYGAIN_TRACK_PEAK").real;
    details.albumGain = row->fields.at("REPLAYGAIN_ALBUM_GAIN").real;
    details.albumPeak = row->fields.at("REPLAYGAIN_ALBUM_PEAK").real;
    return details;
}

} // namespace camel::server
