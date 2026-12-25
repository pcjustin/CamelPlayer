// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Library/LibraryScanner.h"
#include "Server/Library/LibraryNames.h"
#include "Server/Library/LibraryViews.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cwctype>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <future>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <utility>

#include <taglib/aifffile.h>
#include <taglib/dsdifffile.h>
#include <taglib/dsffile.h>
#include <taglib/flacfile.h>
#include <taglib/mp4file.h>
#include <taglib/mpegfile.h>
#include <taglib/tpropertymap.h>
#include <taglib/tfilestream.h>
#include <taglib/wavfile.h>
#include <taglib/tbytevectorstream.h>
#include <taglib/xiphcomment.h>

#include "Common/AudioTypes.h"
#include "Server/Library/CueSheet.h"
#include "Server/Library/DiskTurns.h"
#include "Server/Library/LibraryIdentity.h"
#include "Server/Library/LegacyText.h"
#include "Server/Library/LibraryText.h"
#include "Common/TrackPart.h"
#include "Common/Version.h"
#include "Common/util/Log.h"
#include "Common/util/ScopeExit.h"
#include "Common/platform/FileHandle.h"
#include "Common/platform/Files.h"
#include "Common/platform/FolderListing.h"
#include "Common/platform/FolderWatch.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Storage.h"
#include "Common/platform/Sha256.h"
#include "Common/platform/TextEncoding.h"
#include "Common/platform/TextFolding.h"
#include "Common/platform/Threads.h"
#include "Engine/decode/FormatProbe.h"
#include "Engine/decode/IDecoder.h"

namespace camel::server {
namespace {

using Path = std::filesystem::path;
using Clock = std::chrono::steady_clock;

// A file missing this long from a folder still in the library is deleted (see LibraryScanner::scan).
constexpr int kMissingDays = 30;

int64_t now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// Deletes the files listed in temp.gone with everything that hangs on them: their tracks with tags, lyrics and
// ReplayGain analysis, covers, statistics, favorites and play history, and their queue and playlist entries. Albums and
// covers left without tracks go too. Returns how many files went.
int64_t deleteGoneFiles(sqlite::Database& db) {
    const auto files = db.scalar("SELECT count(*) FROM temp.gone").value_or(0);
    if (!files) return 0;
    db.exec("INSERT OR IGNORE INTO temp.gone SELECT id FROM files WHERE parent_id IN (SELECT id FROM temp.gone);"
            "CREATE TEMP TABLE IF NOT EXISTS shortened(id INTEGER PRIMARY KEY);"
            "DELETE FROM temp.shortened;"
            "INSERT OR IGNORE INTO temp.shortened SELECT playlist_id FROM playlist_items "
            "WHERE file_id IN (SELECT id FROM temp.gone);"
            "DELETE FROM play_events WHERE file_id IN (SELECT id FROM temp.gone);"
            "DELETE FROM stats WHERE file_id IN (SELECT id FROM temp.gone);"
            "DELETE FROM playlist_items WHERE file_id IN (SELECT id FROM temp.gone);"
            "DELETE FROM queue WHERE file_id IN (SELECT id FROM temp.gone);"
            "UPDATE albums SET cover_id=NULL WHERE cover_id IN "
            "(SELECT id FROM covers WHERE file_id IN (SELECT id FROM temp.gone));"
            "DELETE FROM covers WHERE file_id IN (SELECT id FROM temp.gone);"
            "DELETE FROM tracks WHERE file_id IN (SELECT id FROM temp.gone);"
            "DELETE FROM files WHERE id IN (SELECT id FROM temp.gone);"
            "DELETE FROM albums WHERE NOT EXISTS(SELECT 1 FROM tracks WHERE tracks.album_id=albums.id);"
            "DELETE FROM covers WHERE NOT EXISTS(SELECT 1 FROM albums WHERE albums.cover_id=covers.id);"
            // Playlist positions run 0..n-1.
            "UPDATE playlist_items SET position=r.n FROM (SELECT id,row_number() OVER "
            "(PARTITION BY playlist_id ORDER BY position)-1 AS n FROM playlist_items "
            "WHERE playlist_id IN (SELECT id FROM temp.shortened)) r WHERE r.id=playlist_items.id AND position<>r.n;"
            "UPDATE library_revision SET value=value+1 WHERE id=1;"
            "INSERT INTO app_state(key,value) VALUES('library_deletions',1) "
            "ON CONFLICT(key) DO UPDATE SET value=value+1");
    db.prepare("UPDATE playlists SET revision=revision+1,modified=? WHERE id IN (SELECT id FROM temp.shortened)")
        .bind(1,
              std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count())
        .run();
    return files;
}

// The album grouping rules' version; a root grouped by an earlier one is grouped again by its next complete scan.
constexpr int64_t kAlbumGrouping = 4;

Path withoutTrailingSeparators(Path path) {
    while (path != path.root_path() && path.filename().empty()) path = path.parent_path();
    return path;
}

Path resolvedPath(const platform::FileHandle& file) {
    const auto path = file.finalPath();
    if (!path) throw std::runtime_error("cannot resolve library path");
    return withoutTrailingSeparators(platform::pathKey(*path));
}

Path canonicalRoot(const Path& path) {
    const platform::FileHandle file(path, platform::OpenFor::Attributes);
    if (!file) throw std::runtime_error("cannot access library path: " + utf8Of(path));
    return resolvedPath(file);
}

std::string key(const Path& path) {
    return utf8Of(platform::pathKey(path));
}

bool contains(const Path& parent, const Path& child) {
    auto p = parent.begin(), c = child.begin();
    for (; p != parent.end(); ++p, ++c)
        if (c == child.end() || *p != *c) return false;
    return true;
}

// Whether `folder` opens a folder of `root` now spelled another way, in case or composition. The new spelling is scanned
// as itself, and the old one's files are gone.
bool renamedInSpelling(const Path& root, const Path& folder) {
    try {
        const auto resolved = canonicalRoot(folder);
        return resolved != platform::pathKey(folder) && contains(root, resolved) &&
               foldedFileName(utf8Of(resolved)) == foldedFileName(key(folder));
    } catch (const std::exception&) {
        return false; // listing it tells why
    }
}

using Version = library::FileVersion;
using library::fileVersion;
using TrustedIdentity = std::tuple<std::string, std::vector<uint8_t>, int64_t>;

// What a file the scan reads needs of the whole library, read when the first one does: a folder scan whose files are
// all known reads none of it, a third of a second on a library of 86,541 files. Any worker may ask.
class LibraryWide {
public:
    explicit LibraryWide(const LibraryStore& store) : store_(store) {}

    // How the recorded files of `size` were fingerprinted, sampled where both kinds were; none for a size not recorded.
    std::optional<library::Fingerprint> fingerprintOf(int64_t size) {
        load();
        const auto found = hashSizes_.find(size);
        return found == hashSizes_.end() ? std::nullopt : std::optional(found->second);
    }
    bool trusted(const TrustedIdentity& identity) {
        load();
        return trusted_.contains(identity);
    }

private:
    void load() {
        std::call_once(loaded_, [this] {
            auto reader = store_.openReader();
            // Read through the table: through the content_hash index each row is a lookup of its own, which read 274 MB
            // of a 184 MB library.
            auto fingerprints = reader.prepare(
                "SELECT size,MAX(length(content_hash)) FROM files NOT INDEXED WHERE content_hash IS NOT NULL GROUP BY size");
            while (fingerprints.step())
                hashSizes_.emplace(fingerprints.integer(0),
                                   fingerprints.integer(1) == 32 ? library::Fingerprint::Full : library::Fingerprint::Sampled);
            auto identities =
                reader.prepare("SELECT volume_key,file_index,created FROM files WHERE volume_key<>'' AND identity_state=0");
            while (identities.step()) trusted_.emplace(identities.text(0), identities.blob(1), identities.integer(2));
        });
    }

    const LibraryStore& store_;
    std::once_flag loaded_;
    std::map<int64_t, library::Fingerprint> hashSizes_;
    std::set<TrustedIdentity> trusted_;
};

std::string kind(const Path& path) {
    // macOS keeps a file's Finder data beside it as "._name" (AppleDouble) on file systems without forks, such as SMB.
    if (utf8Of(path.filename()).starts_with("._")) return {};
    const auto ext = utf8Of(platform::lowercasedPath(path.extension()));
    if (ext == ".lrc") return "lrc";
    if (ext == ".cue") return "cue";
    if (ext == ".jpg" || ext == ".jpeg" || ext == ".png" || ext == ".webp") return "image";
    for (const auto* e : {".flac", ".m4a", ".mp4", ".wav", ".wave", ".aif", ".aiff", ".aifc", ".aac", ".mp3", ".dsf", ".dff"})
        if (ext == e) return "audio";
    return {};
}

struct Metadata {
    std::string format;
    audio::SourceInfo info;
    TagLib::PropertyMap tags;
    bool cover = false;
    bool lengthEstimated = false;
    std::string cueSheet; // the one it carries
};

std::string cueTag(const TagLib::PropertyMap& tags) {
    const auto values = tags.value("CUESHEET");
    return values.isEmpty() ? std::string{} : values.front().to8Bit(true);
}

Metadata metadata(const Path& path, int64_t fileSize) {
    std::array<char, size_t{64} * 1024> buffer;
    std::ifstream input;
    input.rdbuf()->pubsetbuf(buffer.data(), buffer.size());
    input.open(path, std::ios::binary);
    char signature[4]{};
    input.read(signature, sizeof(signature));
    if (memcmp(signature, "fLaC", 4) == 0) {
        // Skip artwork payloads and let TagLib parse only STREAMINFO and Vorbis comments in memory.
        const auto size = uint64_t(fileSize);
        uint64_t position = 4;
        TagLib::ByteVector blocks("fLaC", 4);
        int lastHeader = 4; // ByteVector indexes by int
        bool last = false, cover = false;
        std::vector<uint8_t> cueBlock;
        do {
            char header[4]{};
            input.read(header, sizeof(header));
            position += sizeof(header);
            const auto type = uint8_t(header[0]) & 0x7f;
            const uint32_t length =
                (uint32_t(uint8_t(header[1])) << 16) | (uint32_t(uint8_t(header[2])) << 8) | uint8_t(header[3]);
            if (!input || position > size || length > size - position || (blocks.size() == 4 && (type != 0 || length != 34)))
                throw audio::Error(audio::ErrorCode::UnsupportedStream, "invalid FLAC metadata block");
            last = (uint8_t(header[0]) & 0x80) != 0;
            if (type == 0 || type == 4) {
                lastHeader = int(blocks.size());
                header[0] = char(type);
                blocks.append(TagLib::ByteVector(header, 4));
                std::string data(length, '\0');
                input.read(data.data(), length);
                if (!input) throw audio::Error(audio::ErrorCode::UnsupportedStream, "truncated FLAC metadata");
                blocks.append(TagLib::ByteVector(data.data(), length));
            } else if (type == 5) {
                cueBlock.resize(length);
                input.read(reinterpret_cast<char*>(cueBlock.data()), length);
            } else {
                cover = cover || type == 6;
                input.seekg(length, std::ios::cur);
            }
            position += length;
        } while (!last);
        blocks[lastHeader] = char(uint8_t(blocks[lastHeader]) | 0x80);
        TagLib::ByteVectorStream stream(blocks);
        TagLib::FLAC::File file(&stream);
        const auto* properties = file.audioProperties();
        if (!file.isValid() || !properties) throw audio::Error(audio::ErrorCode::UnsupportedStream, "invalid FLAC metadata");
        const auto bits = properties->bitsPerSample();
        if ((bits != 16 && bits != 24) || properties->sampleRate() <= 0 || properties->channels() <= 0)
            throw audio::Error(audio::ErrorCode::UnsupportedStream, "unsupported FLAC bit depth");
        Metadata out;
        out.format = "flac";
        out.info.sampleRate = properties->sampleRate();
        out.info.channels = properties->channels();
        out.info.bitsPerSample = bits;
        out.info.totalFrames = properties->sampleFrames();
        out.tags = file.properties();
        // A picture may be kept in the Vorbis comments rather than in a PICTURE block, as the artwork provider reads it.
        auto* comments = file.xiphComment();
        out.cover = cover || (comments && (!comments->pictureList().isEmpty() || comments->contains("COVERART")));
        out.cueSheet = cueTag(out.tags);
        if (out.cueSheet.empty()) out.cueSheet = cueTextOfFlacBlock(cueBlock);
        return out;
    }
    const auto read = readLibraryStream(path);
    const auto format = read.format;
    Metadata out{audio::formatId(format), read.info, {}, false, read.lengthEstimated, {}};
    char header[8]{};
    std::ifstream(path, std::ios::binary).read(header, sizeof(header));
    TagLib::FileStream stream(path.c_str(), true);
    std::unique_ptr<TagLib::File> file;
    switch (format) {
    case audio::AudioFormat::Flac:
        file = std::make_unique<TagLib::FLAC::File>(&stream);
        break;
    case audio::AudioFormat::Wav:
    case audio::AudioFormat::Dts:
    case audio::AudioFormat::Adpcm:
        file = std::make_unique<TagLib::RIFF::WAV::File>(&stream);
        break;
    case audio::AudioFormat::Aiff:
        file = std::make_unique<TagLib::RIFF::AIFF::File>(&stream);
        break;
    case audio::AudioFormat::Alac:
        file = std::make_unique<TagLib::MP4::File>(&stream);
        break;
    case audio::AudioFormat::Mp3:
        file = std::make_unique<TagLib::MPEG::File>(&stream);
        break;
    case audio::AudioFormat::Aac:
        if (memcmp(header + 4, "ftyp", 4) == 0) file = std::make_unique<TagLib::MP4::File>(&stream);
        break;
    case audio::AudioFormat::Dsd:
        if (memcmp(header, "DSD ", 4) == 0)
            file = std::make_unique<TagLib::DSF::File>(&stream);
        else
            file = std::make_unique<TagLib::DSDIFF::File>(&stream);
        break;
    }
    if (file) {
        if (!file->isValid()) throw std::runtime_error("TagLib could not read metadata");
        out.tags = file->properties();
        out.cover = file->complexPropertyKeys().contains("PICTURE");
        out.cueSheet = cueTag(out.tags);
    }
    return out;
}

// Without surrounding spaces, tabs, line breaks or ideographic spaces, which some taggers leave in names.
std::string trimmedTag(std::string text) {
    static constexpr std::string_view kIdeographicSpace = "\xE3\x80\x80", kBlank = " \t\r\n";
    for (bool changed = true; changed;) {
        changed = false;
        while (!text.empty() && kBlank.find(text.back()) != std::string_view::npos) text.pop_back(), changed = true;
        while (!text.empty() && kBlank.find(text.front()) != std::string_view::npos) text.erase(0, 1), changed = true;
        if (text.ends_with(kIdeographicSpace)) text.resize(text.size() - kIdeographicSpace.size()), changed = true;
        if (text.starts_with(kIdeographicSpace)) text.erase(0, kIdeographicSpace.size()), changed = true;
    }
    return text;
}

std::string tag(const Metadata& m, const char* name) {
    const auto values = m.tags.value(name);
    return values.isEmpty() ? std::string{} : trimmedTag(values.front().to8Bit(true));
}

int number(const Metadata& m, const char* name, bool total = false) {
    auto text = tag(m, name);
    if (total) {
        const auto slash = text.find('/');
        if (slash == std::string::npos) return 0;
        text.erase(0, slash + 1);
    }
    int value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return parsed.ec == std::errc{} ? std::max(0, value) : 0;
}

// Taggers write a total under either name, or after the number as n/m.
int total(const Metadata& m, const char* name, const char* otherName, const char* numberName) {
    for (const char* field : {name, otherName})
        if (const int value = number(m, field)) return value;
    return number(m, numberName, true);
}

// DATE holds a year, an ISO date or a compact YYYYMMDD date.
int year(const Metadata& m) {
    int value = number(m, "DATE");
    while (value > 9999) value /= 10;
    return value;
}

// One upsert carries the derived search and sort columns, so the row is written and FTS-indexed once. The loudness
// measured from the audio stays while the file is as it was (`sameAudio`), as its waveform does.
void writeMetadata(sqlite::Database& db, int64_t file, const Metadata& m, std::string_view locale, LibraryNameSplitter& names,
                   bool sameAudio) {
    auto s = db.prepare("INSERT INTO tracks(file_id,title,album,album_artist,artist,composer,genre,year,track_number,track_total,"
                        "disc_number,disc_total,format,sample_rate,bits_per_sample,channels,total_frames,embedded_cover,lyrics,"
                        "length_estimated,title_sort_tag,album_sort_tag,artist_sort_tag,rg_track_gain,rg_track_peak,"
                        "rg_album_gain,rg_album_peak,title_norm,album_norm,artist_norm,title_sort,album_sort,artist_sort,"
                        "album_artist_sort_tag) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?35) "
                        "ON CONFLICT(file_id) DO UPDATE SET "
                        "title=excluded.title,album=excluded.album,album_artist=excluded.album_artist,artist=excluded.artist,"
                        "composer=excluded.composer,genre=excluded.genre,year=excluded.year,track_number=excluded.track_number,"
                        "track_total=excluded.track_total,disc_number=excluded.disc_number,disc_total=excluded.disc_total,"
                        "format=excluded.format,sample_rate=excluded.sample_rate,bits_per_sample=excluded.bits_per_sample,"
                        "channels=excluded.channels,total_frames=excluded.total_frames,embedded_cover=excluded.embedded_cover,"
                        "lyrics=excluded.lyrics,length_estimated=excluded.length_estimated,"
                        "title_sort_tag=excluded.title_sort_tag,album_sort_tag=excluded.album_sort_tag,"
                        "artist_sort_tag=excluded.artist_sort_tag,rg_track_gain=excluded.rg_track_gain,"
                        "rg_track_peak=excluded.rg_track_peak,rg_album_gain=excluded.rg_album_gain,"
                        "rg_album_peak=excluded.rg_album_peak,title_norm=excluded.title_norm,album_norm=excluded.album_norm,"
                        "artist_norm=excluded.artist_norm,title_sort=excluded.title_sort,album_sort=excluded.album_sort,"
                        "artist_sort=excluded.artist_sort,album_artist_sort_tag=excluded.album_artist_sort_tag,"
                        "rg_analysis_gain=CASE WHEN ?34 THEN rg_analysis_gain END,"
                        "rg_analysis_peak=CASE WHEN ?34 THEN rg_analysis_peak END,"
                        "rg_analysis_album_gain=CASE WHEN ?34 THEN rg_analysis_album_gain END,"
                        "rg_analysis_album_peak=CASE WHEN ?34 THEN rg_analysis_album_peak END");
    s.bind(1, file);
    int i = 2;
    for (const auto* field : {"TITLE", "ALBUM", "ALBUMARTIST", "ARTIST", "COMPOSER", "GENRE"}) s.bind(i++, tag(m, field));
    s.bind(8, int64_t(year(m)))
        .bind(9, int64_t(number(m, "TRACKNUMBER")))
        .bind(10, int64_t(total(m, "TRACKTOTAL", "TOTALTRACKS", "TRACKNUMBER")))
        .bind(11, int64_t(number(m, "DISCNUMBER")))
        .bind(12, int64_t(total(m, "DISCTOTAL", "TOTALDISCS", "DISCNUMBER")))
        .bind(13, m.format)
        .bind(14, int64_t(m.info.sampleRate))
        .bind(15, int64_t(m.info.bitsPerSample))
        .bind(16, int64_t(m.info.channels))
        .bind(17, int64_t(m.info.totalFrames))
        .bind(18, int64_t(m.cover))
        .bind(19, tag(m, "LYRICS").empty() ? "none" : "embedded")
        .bind(20, int64_t(m.lengthEstimated));
    i = 21;
    for (const auto* field : {"TITLESORT", "ALBUMSORT", "ARTISTSORT"}) s.bind(i++, tag(m, field));
    for (const auto* field :
         {"REPLAYGAIN_TRACK_GAIN", "REPLAYGAIN_TRACK_PEAK", "REPLAYGAIN_ALBUM_GAIN", "REPLAYGAIN_ALBUM_PEAK"}) {
        if (const auto gain = libraryGain(m.tags, field))
            s.bind(i++, *gain);
        else
            s.bindNull(i++);
    }
    for (const auto* field : {"TITLE", "ALBUM", "ARTIST"}) s.bind(i++, normalizeLibrarySearch(tag(m, field)));
    for (const auto& [field, sortField] : {std::pair{"TITLE", "TITLESORT"}, {"ALBUM", "ALBUMSORT"}, {"ARTIST", "ARTISTSORT"}}) {
        const auto sortTag = tag(m, sortField);
        s.bind(i++, librarySortKey(librarySortSource(sortTag, tag(m, field)), locale));
    }
    s.bind(34, int64_t(sameAudio));
    s.bind(35, tag(m, "ALBUMARTISTSORT"));
    s.run();
    auto row = db.prepare("SELECT id FROM tracks WHERE file_id=?");
    row.bind(1, file).step();
    const int64_t track = row.integer(0);
    if (tag(m, "TITLE").empty()) updateLibraryTrackText(db, track, locale);
    db.prepare("DELETE FROM track_values WHERE track_id=? AND field='genre'").bind(1, track).run();
    db.prepare("DELETE FROM track_tags WHERE track_id=?").bind(1, track).run();
    auto value = db.prepare("INSERT INTO track_values(track_id,field,position,value,sort_source,value_norm,sort_key) "
                            "VALUES(?,?,?,?,?,?,?)");
    auto credit = db.prepare("INSERT INTO track_tags(track_id,field,position,value,sort_source) VALUES(?,?,?,?,?)");
    for (const auto* field : {"ARTIST", "COMPOSER", "GENRE"}) {
        int64_t position = 0;
        const auto sorts = m.tags.value((std::string(field) + "SORT").c_str());
        auto sort = sorts.begin();
        for (const auto& item : m.tags.value(field)) {
            const auto text = trimmedTag(item.to8Bit(true));
            const auto source = sort == sorts.end() ? std::string{} : trimmedTag((sort++)->to8Bit(true));
            if (text.empty()) continue;
            // Artists and composers keep their tags; the names they credit are derived from all tags together.
            if (std::string_view(field) != "GENRE") {
                credit.bind(1, track)
                    .bind(2, platform::lowercased(field))
                    .bind(3, position++)
                    .bind(4, text)
                    .bind(5, source)
                    .run();
                credit.reset();
                names.learn(text);
                continue;
            }
            value.bind(1, track)
                .bind(2, platform::lowercased(field))
                .bind(3, position++)
                .bind(4, text)
                .bind(5, source)
                .bind(6, normalizeLibrarySearch(text))
                .bind(7, librarySortKey(librarySortSource(source, text), locale))
                .run();
            value.reset();
        }
    }
    deriveLibraryNames(db, names, {track});
}

struct Entry {
    Path path;
    std::string kind;
    Version version;
    std::optional<Metadata> metadata;
    std::string error;
    bool rejected = false;
    std::optional<std::vector<uint8_t>> digest;
    bool listedVersion = false;
    std::optional<std::string> cueSheet; // of a .cue read anew
    bool lengthChecked = false;          // its first frame showed its length marked exact is right
};

// Widened: the server answers a handle's FileIdInfo with the listing's 8-byte ID zero-extended to 16 bytes, as Windows
// does for NTFS, so the listing's IDs are widened to match.
enum class ListedIds { Unknown, Accepted, Widened, Rejected };

void widen(Version& version) {
    if (version.index.size() == 8) version.index.resize(16, 0);
}

struct Listing {
    Path path;
    std::vector<Path> children;
    std::vector<Entry> files;
    size_t links = 0;                    // links passed over
    size_t onlineOnly = 0;               // cloud files and folders passed over, their data not on this computer
    std::vector<std::string> keptOnline; // their keys, a folder's ending in a backslash: what the library has stays
    bool complete = true;
    bool refused = false; // this user may not list it: what it held stays as it was
    bool deferred = false;
    std::string error;
    bool fileWork = false;
};

// Without `fileFolders` every album of the root is rebuilt; with them, only the albums of those folders, so a long
// first scan fills the album wall batch by batch.
void addMergedFolders(sqlite::Database& db, int64_t root, std::set<int64_t>& folders) {
    const auto placeOf = [](const std::string& identity) { return identity.substr(0, identity.find('\n')); };
    std::vector<std::pair<std::string, std::string>> merged;
    auto merges = db.prepare("SELECT member,main FROM album_merges");
    while (merges.step()) merged.emplace_back(placeOf(merges.text(0)), placeOf(merges.text(1)));
    if (merged.empty()) return;
    std::map<std::string, int64_t> folderAt;
    std::set<std::string> touched;
    auto rows = db.prepare("SELECT id,path FROM folders WHERE root_id=?");
    rows.bind(1, root);
    while (rows.step()) {
        const auto place = key(pathFromUtf8(rows.text(1)));
        folderAt.emplace(place, rows.integer(0));
        if (folders.contains(rows.integer(0))) touched.insert(place);
    }
    for (size_t before = 0; before != touched.size();) {
        before = touched.size();
        for (const auto& [member, main] : merged)
            if (touched.contains(member) || touched.contains(main)) touched.insert({member, main});
    }
    for (const auto& place : touched)
        if (const auto found = folderAt.find(place); found != folderAt.end()) folders.insert(found->second);
}

void rebuildAlbums(sqlite::Database& db, int64_t root, const std::optional<std::set<int64_t>>& fileFolders = std::nullopt) {
    std::set<int64_t> albumFolders;
    std::string scope;
    if (fileFolders) {
        auto folder = db.prepare("SELECT parent_id,path FROM folders WHERE id=?");
        for (const auto id : *fileFolders) {
            folder.reset();
            if (!folder.bind(1, id).step()) continue;
            const bool disc = !folder.isNull(0) && isDiscFolderName(utf8Of(pathFromUtf8(folder.text(1)).filename()));
            albumFolders.insert(disc ? folder.integer(0) : id);
        }
        if (albumFolders.empty()) return;
        addMergedFolders(db, root, albumFolders);
        std::string list;
        for (const auto id : albumFolders) list += (list.empty() ? "" : ",") + std::to_string(id);
        scope = " AND (f.folder_id IN (" + list + ") OR d.parent_id IN (" + list + "))";
    }
    struct Album {
        int64_t folder = 0;
        int64_t firstFolder = 0, firstDisc = 0;
        int64_t coverTrackFile = 0; // the file of its first track that holds a picture
        std::string title, artist;
        int64_t discs = 0;
        std::map<int64_t, int64_t> years; // tracks by the year they give
        std::set<std::string> artists;
        std::vector<int64_t> tracks;
        std::string identity;              // its folder, title and album artist, which a merge names it by
        std::map<int64_t, int64_t> shifts; // tracks of albums merged into it: how far their discs move
        // The year most of its tracks give, the earlier of two as many give; 0 when none gives one.
        int64_t year() const {
            int64_t best = 0, most = 0;
            for (const auto& [value, count] : years)
                if (count > most) {
                    best = value;
                    most = count;
                }
            return best;
        }
    };
    std::map<std::string, Album> albums;
    struct GroupedTrack {
        int64_t track = 0, folder = 0, year = 0, discs = 0, coverFile = 0, discSet = 0, ownFolder = 0,
                disc = 0; // discSet: by hand, or 0
        std::u16string title;
        std::string albumArtist, artist, place; // place: the album's folder, lowercased
    };
    std::vector<GroupedTrack> grouped;
    auto rows = db.prepare("SELECT t.id,t.album,t.album_artist,t.artist,t.year,f.folder_id,COALESCE(d.parent_id,0),d.path,"
                           "coalesce(f.parent_id,f.id),t.embedded_cover,t.disc_number,t.disc_total,c.split_title,c.disc "
                           "FROM tracks t JOIN files f ON f.id=t.file_id JOIN folders d ON d.id=f.folder_id "
                           "LEFT JOIN track_corrections c ON c.path=f.path "
                           "WHERE f.root_id=? AND f.available=1" +
                           scope + " ORDER BY coalesce(nullif(t.disc_number,0),1),t.track_number,t.id");
    rows.bind(1, root);
    // Each prepared once: compiled for every track and album, they took a large part of a whole root's rebuild.
    auto parent = db.prepare("SELECT path FROM folders WHERE id=?");
    auto setDisc = db.prepare("UPDATE tracks SET disc_number=?1 WHERE id=?2 AND disc_number IS NOT ?1");
    while (rows.step()) {
        const auto track = rows.integer(0);
        const auto discFolder = rows.integer(5);
        const auto parentFolder = rows.integer(6);
        Path folderPath = pathFromUtf8(rows.text(7));
        const bool discSubfolder = parentFolder && isDiscFolderName(utf8Of(folderPath.filename()));
        const auto folder = discSubfolder ? parentFolder : discFolder;
        if (fileFolders && !albumFolders.contains(folder)) continue;
        if (discSubfolder) {
            parent.reset();
            if (parent.bind(1, parentFolder).step()) folderPath = pathFromUtf8(parent.text(0));
        }
        auto title = platform::utf16FromUtf8(albumTitleWithoutDiscSuffix(rows.text(1)));
        int64_t disc = std::max<int64_t>(rows.integer(10), 1);
        if (!rows.integer(10)) {
            const auto discNumber = [](std::u16string_view value) {
                const auto folded = platform::lowercased(std::u16string(value));
                for (size_t i = 0; i < folded.size(); ++i) {
                    if (i &&
                        ((folded[i - 1] >= u'a' && folded[i - 1] <= u'z') || (folded[i - 1] >= u'0' && folded[i - 1] <= u'9')))
                        continue;
                    size_t marker = 0;
                    const std::u16string_view words[] = {u"cd", u"disc", u"disk"};
                    for (const auto word : words)
                        if (std::u16string_view(folded).substr(i, word.size()) == word) marker = word.size();
                    if (!marker && folded[i] == u'碟') marker = 1;
                    if (!marker) continue;
                    size_t n = i + marker;
                    while (n < folded.size() && std::iswspace(folded[n])) ++n;
                    int number = 0;
                    while (n < folded.size() && folded[n] >= u'0' && folded[n] <= u'9')
                        number = number * 10 + (folded[n++] - u'0');
                    if (number) return number;
                }
                return 0;
            };
            const auto originalTitle = platform::utf16FromUtf8(rows.text(1));
            const auto suffixNumber =
                title != originalTitle ? discNumber(std::u16string_view(originalTitle).substr(title.size())) : 0;
            const int inferred = suffixNumber ? suffixNumber : discNumber(pathFromUtf8(rows.text(7)).filename().u16string());
            if (inferred) {
                disc = inferred;
                setDisc.reset();
                setDisc.bind(1, int64_t(inferred)).bind(2, track).run();
            }
        }
        if (title.empty()) title = folderPath.filename().u16string();
        if (!rows.isNull(12)) title = platform::utf16FromUtf8(rows.text(12)); // split into an album of its own by hand
        auto& read = grouped.emplace_back();
        read.discSet = rows.isNull(13) ? 0 : rows.integer(13);
        read.track = track;
        read.folder = folder;
        read.ownFolder = discFolder;
        read.disc = disc;
        read.title = std::move(title);
        read.albumArtist = rows.text(2);
        read.artist = rows.text(3);
        read.year = rows.integer(4);
        read.discs = std::max(rows.integer(10), rows.integer(11));
        read.coverFile = rows.integer(9) != 0 ? rows.integer(8) : 0;
        read.place = key(folderPath);
    }
    // Tracks without an album artist join the album artist the other tracks of their album in the folder give, when they
    // give one: a tag left out does not disagree (OP-R137). Album artists that differ keep their albums apart.
    std::map<std::string, std::set<std::string>> givenArtists; // folder and title: the album artists given, lowercased
    std::map<std::string, std::string> givenSpelling;          // folder and title: an album artist as given
    const auto albumOf = [](const GroupedTrack& t) {
        return std::to_string(t.folder) + "\n" + platform::utf8FromUtf16(platform::lowercased(t.title));
    };
    for (const auto& t : grouped)
        if (!t.albumArtist.empty()) {
            givenArtists[albumOf(t)].insert(platform::lowercased(t.albumArtist));
            givenSpelling.try_emplace(albumOf(t), t.albumArtist);
        }
    for (const auto& t : grouped) {
        auto explicitArtist = t.albumArtist;
        if (const auto given = givenArtists.find(albumOf(t));
            explicitArtist.empty() && given != givenArtists.end() && given->second.size() == 1)
            explicitArtist = givenSpelling.at(albumOf(t));
        const auto keyText = albumOf(t) + "\n" + platform::lowercased(explicitArtist);
        auto& album = albums[keyText];
        album.identity =
            t.place + "\n" + platform::utf8FromUtf16(platform::lowercased(t.title)) + "\n" + platform::lowercased(explicitArtist);
        album.folder = t.folder;
        album.title = platform::utf8FromUtf16(t.title);
        if (t.year) ++album.years[t.year];
        album.discs = std::max({album.discs, t.discs, t.discSet});
        if (!album.firstFolder || t.disc < album.firstDisc) {
            album.firstFolder = t.ownFolder;
            album.firstDisc = t.disc;
        }
        if (!album.coverTrackFile) album.coverTrackFile = t.coverFile;
        if (!explicitArtist.empty())
            album.artist = explicitArtist;
        else if (!t.artist.empty())
            album.artists.insert(t.artist);
        album.tracks.push_back(t.track);
    }
    // Albums merged by hand join the album they were merged into (OP-R137), one this rebuild makes or one an earlier
    // rebuild of another folder made; their discs follow that album's own, in the order they were merged.
    std::vector<std::pair<std::string, std::string>> into;
    {
        auto merges = db.prepare("SELECT member,main FROM album_merges ORDER BY main,position");
        while (merges.step()) into.emplace_back(merges.text(0), merges.text(1));
        merges.reset();
        std::map<std::string, std::string> byIdentity; // an album's identity: its key here
        for (const auto& [key, album] : albums) byIdentity.emplace(album.identity, key);
        auto elsewhere = db.prepare("SELECT id,max(coalesce(disc_count,1),1) FROM albums WHERE identity=?");
        auto ownDiscs = db.prepare("SELECT max(max(coalesce(t.disc_number,0),coalesce(t.disc_total,0),coalesce(t.disc_set,0))) "
                                   "FROM tracks t JOIN files f ON f.id=t.file_id "
                                   "WHERE t.album_id=? AND coalesce(t.disc_shift,0)=0 AND f.available=1");
        auto joinedShift = db.prepare("SELECT disc_shift FROM tracks WHERE id=? AND album_id=? AND disc_shift>0");
        auto join = db.prepare("UPDATE tracks SET album_id=?1,disc_shift=?2 WHERE id=?3");
        auto grow = db.prepare("UPDATE albums SET disc_count=?1 WHERE id=?2");
        for (const auto& [member, main] : into) {
            const auto found = byIdentity.find(member);
            if (found == byIdentity.end()) continue;
            const auto key = found->second;
            auto& from = albums.at(key);
            const int64_t discs = std::max<int64_t>(from.discs, 1);
            if (const auto mainKey = byIdentity.find(main); mainKey != byIdentity.end() && mainKey->second != key) {
                auto& to = albums.at(mainKey->second);
                const int64_t shift = std::max<int64_t>(to.discs, 1);
                for (const auto track : from.tracks) {
                    to.tracks.push_back(track);
                    const auto own = from.shifts.find(track);
                    to.shifts[track] = shift + (own == from.shifts.end() ? 0 : own->second);
                }
                to.discs = shift + discs;
            } else {
                elsewhere.reset();
                if (!elsewhere.bind(1, main).step()) continue; // the album it was merged into is gone: it stays itself
                const int64_t id = elsewhere.integer(0), counted = elsewhere.integer(1);
                elsewhere.reset();
                const auto ownShift = [&](int64_t track) {
                    const auto own = from.shifts.find(track);
                    return own == from.shifts.end() ? int64_t(0) : own->second;
                };
                int64_t joined = 0;
                for (const auto track : from.tracks) {
                    joinedShift.reset();
                    if (!joinedShift.bind(1, track).bind(2, id).step()) continue;
                    const int64_t kept = joinedShift.integer(0) - ownShift(track);
                    joined = joined ? std::min(joined, kept) : kept;
                }
                joinedShift.reset();
                ownDiscs.reset();
                ownDiscs.bind(1, id).step();
                const bool keeps = joined >= std::max<int64_t>(ownDiscs.integer(0), 1);
                ownDiscs.reset();
                const int64_t shift = keeps ? joined : counted;
                for (const auto track : from.tracks) {
                    join.reset();
                    join.bind(1, id).bind(2, shift + ownShift(track)).bind(3, track).run();
                }
                grow.reset();
                grow.bind(1, std::max(counted, shift + discs)).bind(2, id).run();
            }
            byIdentity.erase(found);
            albums.erase(key);
        }
    }
    auto upsert = db.prepare(
        "INSERT INTO albums(folder_id,grouping_key,title,album_artist,year,disc_count,added,title_norm,artist_norm,identity) "
        "VALUES(?,?,?,?,?,?,?,?,?,?) ON CONFLICT(grouping_key) DO UPDATE SET folder_id=excluded.folder_id,"
        "title=excluded.title,album_artist=excluded.album_artist,year=excluded.year,disc_count=excluded.disc_count,"
        "title_norm=excluded.title_norm,artist_norm=excluded.artist_norm,identity=excluded.identity");
    auto setShift = db.prepare("UPDATE tracks SET disc_shift=?1 WHERE id=?2 AND disc_shift IS NOT ?1");
    auto countJoined = db.prepare(
        "UPDATE albums SET disc_count=max(coalesce(disc_count,1),coalesce((SELECT "
        "max(max(coalesce(t.disc_number,0),1)+t.disc_shift) "
        "FROM tracks t JOIN files f ON f.id=t.file_id WHERE t.album_id=?1 AND t.disc_shift>0 AND f.available=1),0)) WHERE id=?1");
    auto discSet = db.prepare("UPDATE tracks SET disc_set=nullif(?1,0) WHERE id=?2 AND disc_set IS NOT nullif(?1,0)");
    for (const auto& t : grouped) {
        discSet.reset();
        discSet.bind(1, t.discSet).bind(2, t.track).run();
    }
    auto row = db.prepare("SELECT id FROM albums WHERE grouping_key=?");
    auto setAlbum = db.prepare("UPDATE tracks SET album_id=?1 WHERE id=?2 AND album_id IS NOT ?1");
    auto images = db.prepare("SELECT id,path,size FROM files WHERE folder_id=? AND kind='image' AND available=1");
    auto clearCover = db.prepare("UPDATE albums SET cover_id=NULL WHERE id=?");
    auto cover = db.prepare("SELECT id FROM covers WHERE source=? AND file_id=?");
    auto addCover = db.prepare("INSERT INTO covers(source,file_id,mime) VALUES(?,?,?)");
    auto setCover = db.prepare("UPDATE albums SET cover_id=? WHERE id=?");
    for (auto& [keyText, album] : albums) {
        if (album.artist.empty()) album.artist = album.artists.size() == 1 ? *album.artists.begin() : "Various Artists";
        upsert.reset();
        upsert.bind(1, album.folder)
            .bind(2, keyText)
            .bind(3, album.title)
            .bind(4, album.artist)
            .bind(5, album.year())
            .bind(6, album.discs)
            .bind(7, now())
            .bind(8, platform::lowercased(album.title))
            .bind(9, platform::lowercased(album.artist))
            .bind(10, album.identity)
            .run();
        row.reset();
        row.bind(1, keyText).step();
        const auto albumId = row.integer(0);
        // Rewriting an unchanged album_id would count as a library change for every track of a rescanned root.
        for (auto track : album.tracks) {
            setAlbum.reset();
            setAlbum.bind(1, albumId).bind(2, track).run();
            const auto shift = album.shifts.find(track);
            setShift.reset();
            setShift.bind(1, shift == album.shifts.end() ? 0 : shift->second).bind(2, track).run();
        }
        if (!into.empty()) {
            countJoined.reset();
            countJoined.bind(1, albumId).run();
        }
        updateLibraryAlbumText(db, albumId);

        // The scan indexed the folder's images, so the cover is chosen without listing the folder again (slow on a NAS).
        int64_t coverFile = 0;
        std::string source;
        std::string mime;
        const auto takeImageOf = [&](int64_t folder) {
            std::optional<std::pair<size_t, const char*>> best;
            int64_t bestFile = 0, bestSize = 0;
            images.reset();
            images.bind(1, folder);
            while (images.step())
                if (const auto rank = folderArtworkRank(pathFromUtf8(images.text(1)));
                    rank && (!best || rank->first < best->first)) {
                    best = rank;
                    bestSize = images.integer(2);
                    bestFile = images.integer(0);
                }
            if (!best || bestSize <= 0 || std::cmp_greater(bestSize, kMaxArtworkBytes)) return;
            source = "folder";
            mime = best->second;
            coverFile = bestFile;
        };
        takeImageOf(album.firstFolder);
        if (!coverFile && album.coverTrackFile) {
            coverFile = album.coverTrackFile;
            source = "embedded";
        }
        if (!coverFile && album.firstFolder != album.folder) takeImageOf(album.folder);
        clearCover.reset();
        clearCover.bind(1, albumId).run();
        if (coverFile) {
            cover.reset();
            cover.bind(1, source).bind(2, coverFile);
            int64_t coverId = 0;
            if (cover.step())
                coverId = cover.integer(0);
            else {
                addCover.reset();
                addCover.bind(1, source).bind(2, coverFile).bind(3, mime).run();
                coverId = db.lastInsertId();
            }
            setCover.reset();
            setCover.bind(1, coverId).bind(2, albumId).run();
        }
    }
    // No reading statement stays open over the deletes.
    row.reset();
    images.reset();
    cover.reset();
    db.exec("DELETE FROM albums WHERE NOT EXISTS(SELECT 1 FROM tracks WHERE tracks.album_id=albums.id);"
            "DELETE FROM covers WHERE NOT EXISTS(SELECT 1 FROM albums WHERE albums.cover_id=covers.id);"
            // Album rows carry no revision trigger; one step covers titles and covers this rebuild changed.
            "UPDATE library_revision SET value=value+1 WHERE id=1");
}

std::string cueText(const Path& path, int64_t size) {
    if (size > int64_t{1024} * 1024) return {}; // no sheet is so long
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open the CUE sheet");
    return utf8FromText({std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()});
}

// What a CUE sheet makes of a file: the tracks it is cut into, or the whole file a track again.
struct Cut {
    struct Part {
        TrackPart part;
        Metadata metadata;
    };
    int64_t file = 0;
    std::string applied; // files.cue_applied: the sheet and the file, "!" before one that does not fit it
    std::vector<Part> parts;
    std::optional<Metadata> whole;
};

Cut cutOf(const CueSheet& sheet, size_t sheetFile, const Path& path, Metadata whole) {
    Cut cut;
    auto parts = cueParts(sheet, sheetFile, whole.info.sampleRate, whole.info.totalFrames);
    // A sheet of one track to a file lists files that are tracks already; only one without a title needs it.
    if (parts.empty() || (parts.size() == 1 && !tag(whole, "TITLE").empty())) {
        cut.whole = std::move(whole);
        return cut;
    }
    const auto set = [](TagLib::PropertyMap& tags, const std::string& name, const std::string& text) {
        tags.replace(name.c_str(), TagLib::StringList(TagLib::String(text, TagLib::String::UTF8)));
    };
    // What the sheet leaves out of the album is what the file's tags say; its own gain is the album's.
    TagLib::PropertyMap album = whole.tags;
    for (const auto& [from, to] : {std::pair{"REPLAYGAIN_TRACK_GAIN", "REPLAYGAIN_ALBUM_GAIN"},
                                   std::pair{"REPLAYGAIN_TRACK_PEAK", "REPLAYGAIN_ALBUM_PEAK"}})
        if (const auto own = album.value(from); album.value(to).isEmpty() && !own.isEmpty()) album.replace(to, own);
    for (const auto* own : {"TITLE", "TITLESORT", "TRACKNUMBER", "TRACKTOTAL", "TOTALTRACKS", "LYRICS", "CUESHEET",
                            "REPLAYGAIN_TRACK_GAIN", "REPLAYGAIN_TRACK_PEAK"})
        album.erase(own);
    for (const auto& [name, text] : sheet.tags) {
        set(album, name, text);
        album.erase(TagLib::String(name + "SORT")); // the file's, for another spelling
    }
    const auto total = std::ranges::count_if(sheet.tracks, [](const CueTrack& t) { return t.audio; });
    for (const auto& [track, first, end] : parts) {
        auto& made = cut.parts.emplace_back();
        made.part = {path, track->number, first, end, whole.info.totalFrames};
        made.metadata = {whole.format, whole.info, album, whole.cover, whole.lengthEstimated && !end, {}};
        made.metadata.info.totalFrames = end ? *end - first : whole.info.totalFrames ? whole.info.totalFrames - first : 0;
        auto& tags = made.metadata.tags;
        if (const auto artist = sheet.tags.find("ALBUMARTIST"); artist != sheet.tags.end()) set(tags, "ARTIST", artist->second);
        char title[16];
        snprintf(title, sizeof(title), "Track %02d", track->number);
        set(tags, "TITLE", title);
        set(tags, "TRACKNUMBER", std::to_string(track->number));
        set(tags, "TRACKTOTAL", std::to_string(total));
        for (const auto& [name, text] : track->tags) set(tags, name, text);
    }
    return cut;
}

// What the sheets of the root, or of `folders`, change: files cut anew, and files whose sheet went. Reads the tags of
// those files, so it runs off the writer.
std::vector<Cut> planCuts(sqlite::Database& db, int64_t root, const std::optional<std::set<int64_t>>& folders,
                          const CancellationToken& token, std::vector<std::string>& diagnostics) {
    constexpr const char* kRules = "1|";
    struct File {
        int64_t id = 0, size = 0, mtime = 0;
        std::string path, sheet, applied;
        bool track = false;
    };
    struct Sheet {
        std::shared_ptr<CueSheet> sheet;
        size_t file = 0;
        const std::string* text = nullptr;
    };
    std::map<int64_t, std::array<std::vector<File>, 2>> found; // by folder: its .cue files and its audio files
    auto rows = db.prepare("SELECT folder_id,kind='audio',id,size,mtime,path,coalesce(cue_sheet,''),coalesce(cue_applied,''),"
                           "EXISTS(SELECT 1 FROM tracks t WHERE t.file_id=files.id) FROM files WHERE root_id=? AND available=1 "
                           "AND parent_id IS NULL AND kind IN ('audio','cue') AND folder_id IN (SELECT folder_id FROM files "
                           "WHERE cue_sheet IS NOT NULL OR cue_applied IS NOT NULL) ORDER BY path");
    rows.bind(1, root);
    while (rows.step())
        if (!folders || folders->contains(rows.integer(0)))
            found[rows.integer(0)][size_t(rows.integer(1))].push_back({rows.integer(2), rows.integer(3), rows.integer(4),
                                                                       rows.text(5), rows.text(6), rows.text(7),
                                                                       rows.integer(8) != 0});
    std::vector<Cut> cuts;
    for (const auto& [folder, files] : found) {
        const auto& [cues, audio] = files;
        std::map<int64_t, Sheet> sheets; // by audio file: a .cue that names it, else its own
        const auto stem = [](const std::string& name) { return foldedFileName(utf8Of(pathFromUtf8(name).stem())); };
        for (const auto& cue : cues) {
            const auto sheet = std::make_shared<CueSheet>(parseCue(cue.sheet));
            for (size_t i = 0; i < sheet->files.size(); ++i) {
                if (std::ranges::none_of(sheet->tracks, [i](const CueTrack& t) { return t.file == i; })) continue;
                // As the sheet names it, another format of that name, as after a conversion, or a sheet's only file by
                // the sheet's own name or beside no other.
                const auto name = sheet->files[i].substr(sheet->files[i].find_last_of("/\\") + 1);
                const auto matching = [&](auto&& same) {
                    const auto at = std::ranges::find_if(audio, [&](const File& f) { return same(f.path); });
                    return at == audio.end() ? nullptr : &*at;
                };
                const auto* file = matching([&](const auto& path) { return utf8Of(pathFromUtf8(path).filename()) == name; });
                if (!file)
                    file = matching([&](const auto& path) {
                        return foldedFileName(utf8Of(pathFromUtf8(path).filename())) == foldedFileName(name);
                    });
                if (!file) file = matching([&](const auto& path) { return stem(path) == stem(name); });
                if (!file && sheet->files.size() == 1)
                    file = matching([&](const auto& path) { return stem(path) == stem(cue.path) || audio.size() == 1; });
                if (file) sheets.try_emplace(file->id, Sheet{sheet, i, &cue.sheet});
            }
        }
        for (const auto& file : audio) {
            if (token.cancelled()) return {};
            if (!file.track && file.applied.empty()) continue; // it cannot be read
            if (!file.sheet.empty() && !sheets.contains(file.id))
                if (auto own = std::make_shared<CueSheet>(parseCue(file.sheet)); !own->tracks.empty())
                    sheets.emplace(file.id, Sheet{std::move(own), 0, &file.sheet});
            const auto sheet = sheets.find(file.id);
            std::string wanted;
            if (sheet != sheets.end()) {
                platform::Sha256 hash;
                hash.update(sheet->second.text->data(), sheet->second.text->size());
                const auto digest = hash.finish();
                wanted = kRules + std::to_string(file.size) + "|" + std::to_string(file.mtime) + "|" +
                         std::to_string(sheet->second.file) + "|";
                char hex[3];
                for (const uint8_t byte : digest) {
                    snprintf(hex, sizeof(hex), "%02x", byte);
                    wanted += hex;
                }
            }
            if (file.track ? file.applied == (wanted.empty() ? "" : "!" + wanted) : file.applied == wanted) continue;
            const auto path = pathFromUtf8(file.path);
            try {
                const auto diskTurn = library::diskTurns().turn(path);
                auto whole = metadata(path, file.size);
                auto cut = sheet == sheets.end() ? Cut{} : cutOf(*sheet->second.sheet, sheet->second.file, path, whole);
                if (sheet == sheets.end()) cut.whole = std::move(whole);
                cut.file = file.id;
                cut.applied = wanted.empty() || cut.parts.empty() ? (wanted.empty() ? "" : "!" + wanted) : wanted;
                cuts.push_back(std::move(cut));
            } catch (const std::exception& e) { // left as it is, and tried again by the next scan that changes something
                diagnostics.push_back(file.path + ": " + e.what());
            }
        }
    }
    return cuts;
}

// A file newly cut gives its place in playlists to its tracks, in order, and its favorites to each; its play history
// stays with it. Queues do so themselves (LocalServer::expandCut).
void passOn(sqlite::Database& db, int64_t file) {
    db.prepare("INSERT INTO stats(file_id,favorite,album_favorite,favorite_at,album_favorite_at) SELECT f.id,s.favorite,"
               "s.album_favorite,s.favorite_at,s.album_favorite_at FROM stats s JOIN files f ON f.parent_id=s.file_id AND "
               "f.available=1 WHERE s.file_id=? AND (s.favorite<>0 OR s.album_favorite<>0) ON CONFLICT(file_id) DO UPDATE SET "
               "favorite=max(favorite,excluded.favorite),album_favorite=max(album_favorite,excluded.album_favorite),"
               "favorite_at=coalesce(favorite_at,excluded.favorite_at),"
               "album_favorite_at=coalesce(album_favorite_at,excluded.album_favorite_at)")
        .bind(1, file)
        .run();
    db.prepare("UPDATE stats SET favorite=0,album_favorite=0,favorite_at=NULL,album_favorite_at=NULL WHERE file_id=? AND "
               "(favorite<>0 OR album_favorite<>0)")
        .bind(1, file)
        .run();
    std::vector<std::pair<int64_t, std::string>> tracks;
    auto children = db.prepare("SELECT id,path FROM files WHERE parent_id=? AND available=1 ORDER BY subsong");
    children.bind(1, file);
    while (children.step()) tracks.emplace_back(children.integer(0), children.text(1));
    struct Item {
        int64_t id = 0, playlist = 0, position = 0, added = 0;
    };
    std::vector<Item> items; // the last first, so a place filled moves none still to be filled
    auto listed = db.prepare("SELECT id,playlist_id,position,added FROM playlist_items WHERE file_id=? ORDER BY position DESC");
    listed.bind(1, file);
    while (listed.step()) items.push_back({listed.integer(0), listed.integer(1), listed.integer(2), listed.integer(3)});
    for (const auto& item : items) {
        db.prepare("UPDATE playlist_items SET position=position+? WHERE playlist_id=? AND position>?")
            .bind(1, int64_t(tracks.size()) - 1)
            .bind(2, item.playlist)
            .bind(3, item.position)
            .run();
        db.prepare("DELETE FROM playlist_items WHERE id=?").bind(1, item.id).run();
        auto insert = db.prepare("INSERT INTO playlist_items(playlist_id,position,file_id,source_description,added) "
                                 "VALUES(?,?,?,?,?)");
        for (size_t i = 0; i < tracks.size(); ++i) {
            insert.reset();
            insert.bind(1, item.playlist)
                .bind(2, item.position + int64_t(i))
                .bind(3, tracks[i].first)
                .bind(4, tracks[i].second)
                .bind(5, item.added)
                .run();
        }
        db.prepare("UPDATE playlists SET revision=revision+1 WHERE id=?").bind(1, item.playlist).run();
    }
}

void applyCut(sqlite::Database& db, const Cut& cut, std::string_view locale, LibraryNameSplitter& names) {
    auto set = db.prepare("UPDATE files SET cue_applied=?1 WHERE id=?2 AND available=1");
    (cut.applied.empty() ? set.bindNull(1) : set.bind(1, cut.applied)).bind(2, cut.file).run();
    if (!db.changes()) return; // it went meanwhile
    std::set<int64_t> kept;
    for (const auto& [part, metadata] : cut.parts) {
        const auto path = key(part.path());
        auto old = db.prepare("SELECT c.id,c.path=?1 AND c.mtime=p.mtime FROM files c JOIN files p ON p.id=c.parent_id WHERE "
                              "c.parent_id=?2 AND c.subsong=?3");
        int64_t id = old.bind(1, path).bind(2, cut.file).bind(3, int64_t(part.number)).step() ? old.integer(0) : 0;
        const bool sameAudio = id && old.integer(1);
        old.reset();
        if (!id) {
            db.prepare("INSERT INTO files(path,kind,size,mtime,available,identity_state,parent_id,subsong,added) SELECT "
                       "?1,kind,0,mtime,0,2,id,?2,added FROM files WHERE id=?3")
                .bind(1, path)
                .bind(2, int64_t(part.number))
                .bind(3, cut.file)
                .run();
            id = db.lastInsertId();
        }
        // identity_state 2 keeps it from being fingerprinted or taken for a moved file: it moves with its file.
        db.prepare("UPDATE files SET available=1,path=?1,(folder_id,root_id,name,mtime,size)=(SELECT folder_id,root_id,name,"
                   "mtime,CASE WHEN ?3>0 THEN size*?2/?3 ELSE size END FROM files p WHERE p.id=files.parent_id) WHERE id=?4")
            .bind(1, path)
            .bind(2, int64_t(metadata.info.totalFrames))
            .bind(3, int64_t(part.fileFrames))
            .bind(4, id)
            .run();
        writeMetadata(db, id, metadata, locale, names, sameAudio);
        kept.insert(id);
    }
    auto children = db.prepare("SELECT id FROM files WHERE parent_id=? AND available=1");
    children.bind(1, cut.file);
    std::vector<int64_t> left;
    while (children.step())
        if (!kept.contains(children.integer(0))) left.push_back(children.integer(0));
    children.reset();
    for (const auto id : left)
        db.prepare("UPDATE files SET available=0,missing_since=? WHERE id=?").bind(1, now()).bind(2, id).run();
    if (cut.whole) {
        writeMetadata(db, cut.file, *cut.whole, locale, names, true);
        return;
    }
    db.prepare("DELETE FROM tracks WHERE file_id=?").bind(1, cut.file).run();
    passOn(db, cut.file);
}

Listing readEntries(Listing out, const std::map<std::string, Version>& known, LibraryWide& wide,
                    const std::set<std::string>& pendingIdentity, const std::set<std::string>& knownHashes, bool reread,
                    const std::set<std::string>& readAgain, const std::set<std::string>& lengthMarkedExact,
                    const CancellationToken& token, const std::function<BackgroundPace()>& pace) {
    const platform::BackgroundMode background(platform::BackgroundMode::Ends::Always);
    // Entries settled by the listing need no file access, so the alias check runs before the first file is opened.
    std::optional<std::string> aliasError;
    bool aliasChecked = false;
    const auto directoryValid = [&] {
        if (!std::exchange(aliasChecked, true)) {
            try {
                if (canonicalRoot(out.path) != platform::pathKey(out.path))
                    throw std::runtime_error("directory now resolves through an alias: " + key(out.path));
            } catch (const std::exception& e) {
                aliasError = e.what();
            }
        }
        return !aliasError;
    };
    // A file is read only while playback leaves its storage a turn; fingerprints wait for it to stop.
    const auto waitTurn = [&] {
        while (pace() == BackgroundPace::Wait && !token.cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    };
    const std::function<bool()> busy = [&] { return pace() != BackgroundPace::Full; };
    for (auto& entry : out.files) {
        if (token.cancelled()) {
            out.complete = false;
            break;
        }
        const auto& child = entry.path;
        const auto& type = entry.kind;
        try {
            const auto fileKey = key(child);
            const auto old = known.find(fileKey);
            if (!entry.listedVersion || (old != known.end() && !old->second.created && old->second.index.size() == 8)) {
                if (!directoryValid()) break;
                waitTurn();
                entry.version = fileVersion(child);
            }
            bool read = reread || old == known.end() || old->second != entry.version || readAgain.contains(fileKey);
            if (!read && lengthMarkedExact.contains(fileKey)) {
                if (!directoryValid()) break;
                read = audio::vbriSamples(child) != 0;
                entry.lengthChecked = !read;
            }
            // A hard disk reads this file alone, its tags and fingerprint together (OP-R135).
            const auto diskTurn = read || type != "image" ? library::diskTurns().turn(child) : std::unique_lock<std::mutex>();
            if (read) {
                if (!directoryValid()) break;
                waitTurn();
                if (type == "audio") entry.metadata = metadata(child, entry.version.size);
                if (type == "cue") entry.cueSheet = cueText(child, entry.version.size);
                // Fingerprinted now, while the start of the file the tags came from is still in the storage's cache: a
                // later pass read each file from a NAS disk again, the slowest part of building a library. The
                // fingerprint also confirms the version; during playback it is left to that pass. Images get none: a
                // cover is chosen again by every scan, so following its moves keeps nothing.
                if (type != "image" && !busy()) {
                    const auto kind = wide.fingerprintOf(entry.version.size).value_or(library::Fingerprint::Sampled);
                    entry.digest = library::fileDigest(child, entry.version, token, busy, kind);
                }
                if (type == "audio" && !entry.digest && fileVersion(child) != entry.version)
                    throw std::runtime_error("file changed during metadata read");
            }
            const bool hashed = old != known.end() && old->second == entry.version && knownHashes.contains(fileKey);
            if (!hashed && !entry.digest && type != "image" &&
                (old == known.end() || !entry.version.sameFile(old->second) || pendingIdentity.contains(fileKey)) &&
                wide.fingerprintOf(entry.version.size) &&
                !wide.trusted({entry.version.volumeKey, entry.version.index, entry.version.created})) {
                if (!directoryValid()) break;
                entry.digest = library::fileDigest(child, entry.version, token, busy, *wide.fingerprintOf(entry.version.size));
                // The file is not recorded yet; the rest of the scan goes on, and only this folder is scanned again.
                if (!entry.digest) {
                    out.deferred = true;
                    throw std::runtime_error("fingerprint deferred while cancelled or playing");
                }
            }
            // A file that cannot be read keeps its record as it was, or is not added yet, and is read again by the next
            // scan; the folder was listed through, so the scan stays complete.
        } catch (const audio::Error& e) {
            entry.error = e.what();
            entry.rejected = e.code() == audio::ErrorCode::UnsupportedStream;
        } catch (const std::exception& e) {
            entry.error = e.what();
        }
    }
    if (aliasError) {
        out.complete = false;
        out.error = *aliasError;
        out.files.clear();
    }
    return out;
}

Listing list(const Path& path, const CancellationToken& token, bool network, std::atomic<ListedIds>& listedIds) {
    const platform::BackgroundMode background(platform::BackgroundMode::Ends::Always);
    Listing out{path};
    std::optional<platform::FileHandle> directory;
    try {
        directory.emplace(path, platform::OpenFor::Listing);
        if (!*directory && platform::meansAccessDenied(directory->error())) {
            out.refused = true;
            out.error = key(path) + ": this user may not list it";
            return out;
        }
        if (!*directory) throw std::runtime_error("cannot access library path: " + utf8Of(path));
        if (resolvedPath(*directory) != platform::pathKey(path))
            throw std::runtime_error("directory now resolves through an alias: " + key(path));
    } catch (const std::exception& e) {
        out.complete = false;
        out.error = e.what();
        return out;
    }
    const auto take = [&](platform::FolderEntry& item) {
        if (item.link) {
            ++out.links;
            return;
        }
        const Path child = path / item.name;
        if (item.onlineOnly) {
            ++out.onlineOnly;
            out.keptOnline.push_back(key(child) + (item.folder ? CAMEL_LIBRARY_SEPARATOR : ""));
            return;
        }
        if (item.folder) {
            out.children.push_back(child);
            return;
        }
        const auto type = kind(child);
        if (type.empty()) return;
        auto& entry = out.files.emplace_back(Entry{child, type});
        entry.listedVersion = item.version.has_value();
        if (item.version) entry.version = *std::move(item.version);
    };
    if (network && listedIds.load() != ListedIds::Rejected) {
        if (auto entries = platform::entriesWithVersions(*directory, [&] { return token.cancelled(); })) {
            for (auto& item : *entries) {
                if (token.cancelled()) {
                    out.complete = false;
                    break;
                }
                take(item);
            }
            // One direct query per scan confirms the server reports the same IDs as a file handle.
            if (listedIds.load() == ListedIds::Unknown && !out.files.empty()) {
                auto found = ListedIds::Rejected;
                try {
                    const auto direct = library::fileVersion(out.files.front().path);
                    auto listed = out.files.front().version;
                    if (direct == listed) {
                        found = ListedIds::Accepted;
                    } else {
                        widen(listed);
                        if (direct == listed) found = ListedIds::Widened;
                    }
                } catch (const std::exception&) {
                }
                auto expected = ListedIds::Unknown;
                if (found == ListedIds::Rejected)
                    listedIds = ListedIds::Rejected;
                else
                    listedIds.compare_exchange_strong(expected, found);
            }
            if (listedIds.load() == ListedIds::Rejected)
                for (auto& entry : out.files) entry.listedVersion = false;
            if (listedIds.load() == ListedIds::Widened)
                for (auto& entry : out.files) widen(entry.version);
            return out;
        }
        if (!token.cancelled()) listedIds = ListedIds::Rejected;
    }
    directory.reset();
    const auto listed = platform::listFolder(path, [&](platform::FolderEntry& item) {
        if (token.cancelled()) return false;
        take(item);
        return true;
    });
    if (listed.end == platform::ListingEnd::Stopped) out.complete = false;
    if (listed.end == platform::ListingEnd::Refused) {
        out.complete = false;
        out.error = key(path) + ": directory listing failed (" + std::to_string(listed.error) + ")";
    }
    if (listed.end == platform::ListingEnd::Interrupted && !token.cancelled()) {
        out.complete = false;
        out.error = key(path) + ": directory enumeration interrupted";
    }
    return out;
}

} // namespace

LibraryStream readLibraryStream(const Path& path) {
    LibraryStream stream;
    stream.format = audio::probeFormat(path);
    if (stream.format == audio::AudioFormat::Mp3)
        stream.info = audio::probeMp3Info(path, stream.lengthEstimated);
    else if (stream.format == audio::AudioFormat::Aac)
        stream.info = audio::probeAacInfo(path);
    else
        stream.info = audio::openDecoder(path, stream.format)->info();
    if (stream.format == audio::AudioFormat::Dsd) {
        stream.info.sampleRate *= 8;
        stream.info.totalFrames *= 8;
    }
    return stream;
}

std::optional<double> libraryGain(const TagLib::PropertyMap& tags, const char* name) {
    const auto values = tags.value(name);
    if (values.isEmpty()) return std::nullopt;
    const auto value = trimmedTag(values.front().to8Bit(true));
    char* end = nullptr;
    const double parsed = std::strtod(value.c_str(), &end);
    return end != value.c_str() && std::isfinite(parsed) ? std::optional(parsed) : std::nullopt;
}

Path canonicalLibraryPath(const Path& path) {
    const auto part = trackPart(path);
    return platform::pathKey(platform::spellingOnDisk(part ? canonicalRoot(part->file) / path.filename() : canonicalRoot(path)));
}

Path spelledLibraryPath(const Path& path) {
    return withoutTrailingSeparators(platform::pathKey(platform::extendedSpelling(path.lexically_normal().make_preferred())));
}

int64_t LibraryScanner::addRoot(const Path& path) {
    if (!platform::FileHandle(path, platform::OpenFor::Attributes))
        throw audio::Error(audio::ErrorCode::FileOpen, "cannot access library path: " + utf8Of(path));
    const Path resolved = platform::pathKey(platform::spellingOnDisk(canonicalRoot(path)));
    if (!platform::stateOf(resolved).folder) throw std::invalid_argument("root must be a directory");
    // A root beside the others is registered at once, even while another root's scan runs (a first NAS scan takes
    // hours); one that absorbs existing roots first stops their scans, which would otherwise write their old root ids.
    std::vector<int64_t> absorbed;
    {
        auto db = store_.openReader();
        auto roots = db.prepare("SELECT id,path FROM roots WHERE removed IS NULL");
        while (roots.step()) {
            const Path existing = pathFromUtf8(roots.text(1));
            if (contains(resolved, existing) && !contains(existing, resolved)) absorbed.push_back(roots.integer(0));
        }
    }
    std::vector<std::unique_lock<std::mutex>> stopped;
    std::unique_lock<std::mutex> crossRoot;
    if (!absorbed.empty()) {
        {
            std::lock_guard jobsLock(store_.jobsMutex_);
            for (const auto child : absorbed) {
                const auto [first, last] = store_.jobs_.equal_range(child);
                for (auto job = first; job != last; ++job) job->second.cancel();
            }
        }
        for (const auto child : absorbed) stopped.emplace_back(rootLock(child));
        crossRoot = std::unique_lock(store_.scanMutex_);
    }
    int64_t id = 0;
    store_
        .write([&](sqlite::Database& db) {
            auto roots = db.prepare("SELECT id,path FROM roots WHERE removed IS NULL");
            std::vector<int64_t> children;
            while (roots.step()) {
                const Path existing = pathFromUtf8(roots.text(1));
                if (contains(existing, resolved)) {
                    id = roots.integer(0);
                    return;
                }
                if (contains(resolved, existing)) children.push_back(roots.integer(0));
            }
            db.prepare("INSERT INTO roots(path,added) VALUES(?,?) ON CONFLICT(path) DO UPDATE SET removed=NULL")
                .bind(1, key(resolved))
                .bind(2, now())
                .run();
            auto root = db.prepare("SELECT id FROM roots WHERE path=?");
            root.bind(1, key(resolved)).step();
            id = root.integer(0);
            for (const auto child : children) {
                for (const auto* table : {"folders", "files"})
                    db.prepare(std::string("UPDATE ") + table + " SET root_id=? WHERE root_id=?")
                        .bind(1, id)
                        .bind(2, child)
                        .run();
                db.prepare("UPDATE roots SET removed=? WHERE id=?").bind(1, now()).bind(2, child).run();
            }
        })
        .get();
    return id;
}

std::mutex& LibraryScanner::rootLock(int64_t root) {
    std::lock_guard lock(store_.jobsMutex_);
    auto& mutex = store_.rootLocks_[root];
    if (!mutex) mutex = std::make_unique<std::mutex>();
    return *mutex;
}

std::function<BackgroundPace()> LibraryScanner::pace(const Path& root) const {
    return [this, root] {
        if (coversShown_ && coversShown_()) return BackgroundPace::Wait;
        return backgroundPace(playback_ ? playback_() : PlaybackReads{}, root);
    };
}

namespace {

std::string oneAtATimeKey(int64_t root) {
    return "root_one_at_a_time:" + std::to_string(root);
}

} // namespace

void LibraryScanner::setOneAtATime(int64_t root, bool oneAtATime) {
    Path path;
    store_
        .write([&](sqlite::Database& db) {
            auto row = db.prepare("SELECT path FROM roots WHERE id=? AND removed IS NULL");
            if (!row.bind(1, root).step()) throw std::invalid_argument("unknown library root");
            path = pathFromUtf8(row.text(0));
            db.prepare("INSERT OR REPLACE INTO app_state(key,value) VALUES(?,?)")
                .bind(1, oneAtATimeKey(root))
                .bind(2, int64_t(oneAtATime))
                .run();
        })
        .get();
    library::diskTurns().choose(path, oneAtATime);
}

namespace {

// The roots holding the tracks of `album`; its identity, given by a rebuild of those roots when none has given it yet.
std::pair<std::string, std::set<int64_t>> albumIdentity(sqlite::Database& db, int64_t album) {
    std::set<int64_t> roots;
    auto rows = db.prepare("SELECT DISTINCT f.root_id FROM tracks t JOIN files f ON f.id=t.file_id WHERE t.album_id=?");
    rows.bind(1, album);
    while (rows.step()) roots.insert(rows.integer(0));
    rows.reset();
    if (roots.empty()) throw std::invalid_argument("unknown album");
    const auto identity = [&] {
        auto row = db.prepare("SELECT identity FROM albums WHERE id=?");
        return row.bind(1, album).step() && !row.isNull(0) ? row.text(0) : std::string();
    };
    if (auto known = identity(); !known.empty()) return {known, roots};
    for (const auto root : roots) rebuildAlbums(db, root);
    auto known = identity();
    if (known.empty()) throw std::invalid_argument("album without an identity");
    return {known, roots};
}

} // namespace

void LibraryScanner::mergeAlbums(int64_t main, const std::vector<int64_t>& others) {
    store_
        .write([&](sqlite::Database& db) {
            auto [into, roots] = albumIdentity(db, main);
            auto position = db.scalar("SELECT max(position) FROM album_merges").value_or(0);
            auto add = db.prepare("INSERT OR REPLACE INTO album_merges(member,main,position) VALUES(?,?,?)");
            auto follow = db.prepare("UPDATE album_merges SET main=?1 WHERE main=?2");
            for (const auto other : others) {
                if (other == main) continue;
                auto [member, more] = albumIdentity(db, other);
                roots.merge(more);
                follow.reset();
                follow.bind(1, into).bind(2, member).run(); // what was merged into it goes along
                add.reset();
                add.bind(1, member).bind(2, into).bind(3, ++position).run();
            }
            for (const auto root : roots) rebuildAlbums(db, root);
        })
        .get();
}

namespace {

// The files and roots of `tracks`, for corrections kept by each file's path.
std::vector<std::pair<std::string, int64_t>> trackFiles(sqlite::Database& db, const std::vector<int64_t>& tracks) {
    std::vector<std::pair<std::string, int64_t>> files;
    auto row = db.prepare("SELECT f.path,f.root_id FROM tracks t JOIN files f ON f.id=t.file_id WHERE t.id=?");
    for (const auto track : tracks) {
        row.reset();
        if (row.bind(1, track).step()) files.emplace_back(row.text(0), row.integer(1));
    }
    return files;
}

} // namespace

void LibraryScanner::splitTracks(const std::vector<int64_t>& tracks, const std::string& title) {
    if (title.empty()) throw std::invalid_argument("a split album needs a title");
    store_
        .write([&](sqlite::Database& db) {
            std::set<int64_t> roots;
            auto from = db.prepare("SELECT a.identity FROM tracks t JOIN albums a ON a.id=t.album_id WHERE t.id=?");
            auto split = db.prepare("INSERT INTO track_corrections(path,split_title,split_from) VALUES(?1,?2,?3) "
                                    "ON CONFLICT(path) DO UPDATE SET split_title=?2,split_from=coalesce(split_from,?3)");
            for (const auto track : tracks) {
                from.reset();
                const auto identity = from.bind(1, track).step() && !from.isNull(0) ? from.text(0) : std::string();
                from.reset();
                for (const auto& [path, root] : trackFiles(db, {track})) {
                    split.reset();
                    split.bind(1, path).bind(2, title).bind(3, identity).run();
                    roots.insert(root);
                }
            }
            for (const auto root : roots) rebuildAlbums(db, root);
        })
        .get();
}

void LibraryScanner::undoSplit(int64_t album) {
    store_
        .write([&](sqlite::Database& db) {
            const auto [identity, roots] = albumIdentity(db, album);
            std::set<int64_t> touched = roots;
            auto split = db.prepare("SELECT c.path,f.root_id FROM track_corrections c JOIN files f ON f.path=c.path "
                                    "WHERE c.split_from=?");
            split.bind(1, identity);
            while (split.step()) touched.insert(split.integer(1));
            split.reset();
            db.prepare("UPDATE track_corrections SET split_title=NULL,split_from=NULL WHERE split_from=?1 OR path IN "
                       "(SELECT f.path FROM tracks t JOIN files f ON f.id=t.file_id WHERE t.album_id=?2)")
                .bind(1, identity)
                .bind(2, album)
                .run();
            db.exec("DELETE FROM track_corrections WHERE split_title IS NULL AND disc IS NULL");
            for (const auto root : touched) rebuildAlbums(db, root);
        })
        .get();
}

void LibraryScanner::setTrackDisc(const std::vector<int64_t>& tracks, std::optional<int64_t> disc) {
    if (disc && (*disc < 1 || *disc > 999)) throw std::invalid_argument("a disc from 1 to 999");
    store_
        .write([&](sqlite::Database& db) {
            std::set<int64_t> roots;
            auto set =
                db.prepare("INSERT INTO track_corrections(path,disc) VALUES(?1,?2) ON CONFLICT(path) DO UPDATE SET disc=?2");
            for (const auto& [path, root] : trackFiles(db, tracks)) {
                set.reset();
                set.bind(1, path);
                if (disc)
                    set.bind(2, *disc);
                else
                    set.bindNull(2);
                set.run();
                roots.insert(root);
            }
            db.exec("DELETE FROM track_corrections WHERE split_title IS NULL AND disc IS NULL");
            for (const auto root : roots) rebuildAlbums(db, root);
        })
        .get();
}

void LibraryScanner::unmergeAlbum(int64_t album) {
    store_
        .write([&](sqlite::Database& db) {
            const auto [identity, roots] = albumIdentity(db, album);
            db.prepare("DELETE FROM album_merges WHERE main=?").bind(1, identity).run();
            for (const auto root : roots) rebuildAlbums(db, root);
        })
        .get();
}

void LibraryScanner::applyOneAtATime() {
    auto db = store_.openReader();
    auto rows = db.prepare("SELECT r.id,r.path,s.value FROM roots r JOIN app_state s ON s.key='root_one_at_a_time:'||r.id "
                           "WHERE r.removed IS NULL");
    while (rows.step()) library::diskTurns().choose(pathFromUtf8(rows.text(1)), rows.integer(2) != 0);
}

std::future<void> LibraryScanner::removeRoot(int64_t root) {
    {
        std::lock_guard lock(store_.jobsMutex_);
        const auto [first, last] = store_.jobs_.equal_range(root);
        for (auto job = first; job != last; ++job) job->second.cancel();
        store_
            .write([root](sqlite::Database& db) {
                auto existing = db.prepare("SELECT 1 FROM roots WHERE id=?");
                if (!existing.bind(1, root).step()) throw std::invalid_argument("unknown library root");
                db.prepare("UPDATE roots SET removed=COALESCE(removed,?),online=0 WHERE id=?").bind(1, now()).bind(2, root).run();
                db.prepare("UPDATE files SET available=0 WHERE root_id=?").bind(1, root).run();
            })
            .get();
    }
    return deleteRemovedRoots();
}

std::future<void> LibraryScanner::deleteRemovedRoots() {
    auto reader = store_.openReader();
    if (!reader.prepare("SELECT 1 FROM roots WHERE removed IS NOT NULL").step()) {
        std::promise<void> none;
        none.set_value();
        return none.get_future();
    }
    // The cancelled scans of these roots write nothing more, as each write checks its token first.
    auto deleted = store_.write([](sqlite::Database& db) {
        std::vector<int64_t> roots;
        auto removed = db.prepare("SELECT id FROM roots WHERE removed IS NOT NULL");
        while (removed.step()) roots.push_back(removed.integer(0));
        db.exec("CREATE TEMP TABLE IF NOT EXISTS gone(id INTEGER PRIMARY KEY);"
                "DELETE FROM temp.gone;"
                "INSERT INTO temp.gone SELECT f.id FROM files f JOIN roots r ON r.id=f.root_id WHERE r.removed IS NOT NULL");
        const auto files = deleteGoneFiles(db);
        db.exec("UPDATE albums SET folder_id=NULL WHERE folder_id IN "
                "(SELECT d.id FROM folders d JOIN roots r ON r.id=d.root_id WHERE r.removed IS NOT NULL);"
                "DELETE FROM folders WHERE root_id IN (SELECT id FROM roots WHERE removed IS NOT NULL);"
                "DELETE FROM roots WHERE removed IS NOT NULL");
        auto state = db.prepare("DELETE FROM app_state WHERE key=?");
        for (const auto root : roots)
            for (const auto* prefix : {"library_derived_dirty:", "library_refused_read:", "library_refused_from:",
                                       "library_reread:", "library_album_grouping:", "library_storage:", "root_one_at_a_time:"}) {
                state.reset();
                state.bind(1, prefix + std::to_string(root)).run();
            }
        deriveLibraryNames(db, loadLibraryNames(db));
        log::info("library: %zu removed folders deleted with %lld files", roots.size(), static_cast<long long>(files));
    });
    store_.compact();
    // Queued after the delete, so its result is known by then: a failed delete reaches the caller.
    return store_.write([deleted = std::make_shared<std::future<void>>(std::move(deleted))](sqlite::Database&) {
        try {
            deleted->get();
        } catch (const std::exception& e) {
            log::warn("library: removed folders were not deleted: %s", e.what());
            throw;
        }
    });
}

ScanReport LibraryScanner::scan(int64_t root, const CancellationToken& request, const std::vector<Path>& folders) {
    ++store_.activeScans_;
    const ScopeExit finishScan([this] { --store_.activeScans_; });
    std::lock_guard lock(rootLock(root));
    auto token = request.child();
    decltype(store_.jobs_)::iterator registration;
    {
        std::lock_guard jobsLock(store_.jobsMutex_);
        registration = store_.jobs_.emplace(root, token);
    }
    const ScopeExit unregister([&] {
        std::lock_guard jobsLock(store_.jobsMutex_);
        store_.jobs_.erase(registration);
    });
    int64_t found = 0, checked = 0;
    bool finishing = false;
    ++store_.scanning_;
    const ScopeExit idle([&] {
        --store_.scanning_;
        store_.scanFound_ -= found;
        store_.scanChecked_ -= checked;
        if (finishing) --store_.scanFinishing_;
    });
    ScanReport report;
    auto reader = store_.openReader();
    auto row = reader.prepare("SELECT path FROM roots WHERE id=? AND removed IS NULL");
    if (!row.bind(1, root).step()) throw std::invalid_argument("unknown or removed library root");
    const Path path = pathFromUtf8(row.text(0));
    row.reset();
    // More in-flight metadata requests hide SMB latency; playback still limits the storage to one worker.
    const bool network = isNetworkPath(path);
    // A hard disk is read by one worker in folder order, the heads seeking between files no more than they must.
    const unsigned idleWorkers = network ? 16u : library::diskTurns().seeks(path) ? 1u : 4u;
    std::atomic<ListedIds> listedIds = ListedIds::Unknown;
    const auto pace = this->pace(path);
    std::vector<Path> subtrees;
    for (const auto& folder : folders)
        if (contains(path, folder) && folder != path) subtrees.push_back(folder);
    const bool partial = !subtrees.empty();
    const auto started = std::chrono::steady_clock::now();
    const auto seconds = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(); };
    if (!partial) log::info("library: scanning %s", key(path).c_str());
    if (token.cancelled()) return report;
    if (const platform::FileHandle folder(path, platform::OpenFor::Listing); !folder) {
        report.rootError = folder.error();
        report.online = false;
        report.diagnostics.push_back("root unavailable (" + std::to_string(report.rootError) + "): " + key(path));
        store_.write([root](sqlite::Database& db) { db.prepare("UPDATE roots SET online=0 WHERE id=?").bind(1, root).run(); })
            .get();
        return report;
    }
    // How the root reads on disk, for the folder pages and Settings; the scan is reading this storage anyway. Only once it
    // is reached: unreached, it would read as its lowercase key, and the name kept for while it is away would be lost.
    const auto display = partial ? std::string{} : libraryDisplayPath(key(path));
    const auto rootName = utf8Of(pathFromUtf8(display).filename());
    if (!partial)
        store_
            .write([&](sqlite::Database& db) {
                db.prepare("UPDATE roots SET display=?1,location=?2 WHERE id=?3 AND (display IS NOT ?1 OR location IS NOT ?2)")
                    .bind(1, display)
                    .bind(2, libraryLocation(key(path)))
                    .bind(3, root)
                    .run();
            })
            .get();
    std::map<std::string, Version> known;
    std::set<std::string> pendingIdentity;
    std::set<std::string> knownHashes;
    // A folder scan lists only its subtrees, so it needs only their rows: a path range over the files.path index.
    const std::string fileRows =
        "SELECT path,size,mtime,volume_serial,file_index,created,volume_key,identity_state,content_hash IS NOT NULL "
        "FROM files WHERE root_id=? AND available=1";
    const auto load = [&](sqlite::Statement& files) {
        while (files.step()) {
            known.emplace(files.text(0), library::storedVersion(files, 1));
            if (files.integer(7)) pendingIdentity.insert(files.text(0));
            if (files.integer(8)) knownHashes.insert(files.text(0));
        }
    };
    if (partial) {
        for (const auto& folder : subtrees) {
            const auto below = key(folder);
            auto files = reader.prepare(fileRows + " AND path>?||'" CAMEL_LIBRARY_SEPARATOR
                                                   "' AND path<?||'" CAMEL_LIBRARY_PAST_SEPARATOR "'");
            files.bind(1, root).bind(2, below).bind(3, below);
            load(files);
        }
    } else {
        auto files = reader.prepare(fileRows);
        files.bind(1, root);
        load(files);
    }
    // A newer CamelPlayer may read audio files an earlier one refused, such as ADPCM WAV files, and estimate the length
    // of an MP3 without a header better, so a complete scan reads them again once per version, and files of ten minutes
    // or more, which may carry a CUE sheet that one before 0.7.0 did not look for. An earlier one also
    // marked the estimated length of an MP3 with a VBRI header as exact; such a file shows by its first frame. A file cut
    // by a sheet has no track of its own either, and was not refused.
    const auto refusedKey = "library_refused_read:" + std::to_string(root);
    // The scan generation at which this version began reading them, so a scan after an interrupted one leaves out the
    // files this version has read or checked since: each is written with its scan's generation.
    const auto refusedFromKey = "library_refused_from:" + std::to_string(root);
    // A folder scan works it out on the writer when it first writes a file.
    std::optional<int64_t> generationValue;
    const auto generationIn = [&](sqlite::Database& db) {
        if (!generationValue) generationValue = db.scalar("SELECT COALESCE(MAX(last_seen),0)+1 FROM files");
        return generationValue.value();
    };
    if (!partial) generationIn(reader);
    std::set<std::string> readAgain, lengthMarkedExact;
    auto refusedVersion = reader.prepare("SELECT value FROM app_state WHERE key=?");
    refusedVersion.bind(1, refusedKey);
    if (!partial && (!refusedVersion.step() || refusedVersion.text(0) != CAMEL_VERSION_STRING)) {
        const std::string prefix = std::string(CAMEL_VERSION_STRING) + " ";
        auto from = reader.prepare("SELECT value FROM app_state WHERE key=?");
        from.bind(1, refusedFromKey);
        int64_t since = *generationValue;
        if (from.step() && from.text(0).starts_with(prefix))
            since = std::stoll(from.text(0).substr(prefix.size()));
        else
            store_
                .write([&](sqlite::Database& db) {
                    db.prepare("INSERT OR REPLACE INTO app_state(key,value) VALUES(?,?)")
                        .bind(1, refusedFromKey)
                        .bind(2, prefix + std::to_string(*generationValue))
                        .run();
                })
                .get();
        auto rows = reader.prepare("SELECT path,EXISTS(SELECT 1 FROM tracks t WHERE t.file_id=f.id AND t.format='mp3' AND "
                                   "t.length_estimated=0) FROM files f WHERE root_id=? AND available=1 AND kind='audio' AND "
                                   "COALESCE(last_seen,0)<? AND (f.cue_applied IS NULL AND NOT EXISTS(SELECT 1 FROM tracks t "
                                   "WHERE t.file_id=f.id) OR "
                                   "EXISTS(SELECT 1 FROM tracks t WHERE t.file_id=f.id AND (t.format='mp3' OR "
                                   "t.total_frames>=600*t.sample_rate)))");
        rows.bind(1, root).bind(2, since);
        while (rows.step()) (rows.integer(1) ? lengthMarkedExact : readAgain).insert(rows.text(0));
    }
    // A new file is fingerprinted like the recorded files of its size.
    LibraryWide wide(store_);
    // What this scan found, on the writer's thread. Kept here because writing it to every row would rewrite the whole
    // table at each scan of a library that has not changed.
    std::unordered_set<int64_t> present;
    std::deque<Listing> pending;
    if (!partial) pending.push_back(Listing{path});
    bool complete = true;
    size_t unreadFiles = 0, unlistedFolders = 0;
    // Folders this user may not list, as System Volume Information under a drive: their files are not marked missing.
    std::vector<std::string> refused;
    // Cloud files whose data is online only, passed over unread: not marked missing either.
    std::unordered_set<std::string> keptOnline;
    std::unordered_set<std::string> listedFolders;
    for (const auto& folder : subtrees) {
        const auto state = platform::stateOf(folder);
        if (state.folder) {
            if (!renamedInSpelling(path, folder)) pending.push_back(Listing{folder});
            continue;
        }
        // Only a folder that is not there loses its files. One that cannot be checked, as when a share blinks or the
        // folder is being renamed, keeps them, and is left for the monitor to scan again.
        if (!state.there && !platform::meansMissing(state.error)) {
            complete = false;
            report.deferred.push_back(folder);
            report.diagnostics.push_back(key(folder) + ": " + std::to_string(state.error));
            ++unlistedFolders;
        }
    }
    std::deque<std::future<Listing>> active;
    std::vector<Entry> batch;
    const auto derivedKey = "library_derived_dirty:" + std::to_string(root);
    auto dirty = reader.prepare("SELECT 1 FROM app_state WHERE key=?");
    bool derivedChanged = dirty.bind(1, derivedKey).step();
    dirty.reset();
    const auto rereadKey = "library_reread:" + std::to_string(root);
    dirty.bind(1, rereadKey);
    const bool reread = dirty.step();
    dirty.reset();
    // Albums grouped by the rules of an earlier version are grouped again once (OP-R137: tracks without an album artist).
    const auto groupingKey = "library_album_grouping:" + std::to_string(root);
    auto grouping = reader.prepare("SELECT value FROM app_state WHERE key=?");
    const bool regroup = !grouping.bind(1, groupingKey).step() || grouping.integer(0) != kAlbumGrouping;
    grouping.reset();
    derivedChanged = derivedChanged || reread || regroup;
    // What an earlier scan left to rebuild may lie outside the folders this one scans.
    const bool rebuildOwed = derivedChanged;
    // The names the library knows, read by the first batch that writes tags; only the writer thread touches it.
    std::optional<LibraryNameSplitter> names;
    // Writes run in submission order on the store's writer; the dispatcher waits only when several are outstanding.
    std::deque<std::future<void>> writes;
    // A write whose get() threw has given up its state; waiting on it again would throw out of this destructor.
    const ScopeExit drainWrites([&] {
        for (auto& write : writes)
            if (write.valid()) write.wait();
    });
    const auto submit = [&](std::function<void(sqlite::Database&)> work) {
        writes.push_back(store_.write(std::move(work)));
        while (!writes.empty() &&
               (writes.size() > 4 || writes.front().wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
            writes.front().get();
            writes.pop_front();
        }
    };
    auto flush = [&] {
        if (batch.empty()) return;
        auto entries = std::make_shared<std::vector<Entry>>(std::move(batch));
        batch.clear();
        submit([&, entries](sqlite::Database& db) {
            if (token.cancelled()) return;
            auto named = db.prepare("UPDATE files SET name=? WHERE id=? AND name IS NULL");
            auto old = db.prepare("SELECT id,size,mtime,volume_serial,file_index,created,volume_key,root_id FROM files WHERE "
                                  "path=? AND available=1");
            auto folders = db.prepare("SELECT id FROM folders WHERE path=?");
            auto localeRow = db.prepare("SELECT value FROM app_state WHERE key='sort_locale'");
            const std::string locale = localeRow.step() ? localeRow.text(0) : "zh-TW";
            std::set<int64_t> trackFolders;
            auto ungrouped = db.prepare("SELECT f.folder_id FROM tracks t JOIN files f ON f.id=t.file_id "
                                        "WHERE t.file_id=? AND t.album_id IS NULL LIMIT 1");
            for (const auto& entry : *entries) {
                const auto p = key(entry.path);
                old.reset();
                old.bind(1, p);
                int64_t file = old.step() ? old.integer(0) : 0;
                if (!entry.error.empty() && !entry.rejected) {
                    if (file) present.insert(file);
                    continue;
                }
                if (file && old.integer(7) == root && library::storedVersion(old, 1) == entry.version && entry.error.empty() &&
                    !entry.digest && !entry.metadata && !entry.cueSheet) {
                    present.insert(file);
                    named.bind(1, utf8Of(entry.path.filename())).bind(2, file).run();
                    named.reset();
                    if (entry.lengthChecked)
                        db.prepare("UPDATE files SET last_seen=? WHERE id=?").bind(1, generationIn(db)).bind(2, file).run();
                    // Tracks indexed by an interrupted first scan have no album yet.
                    ungrouped.reset();
                    if (ungrouped.bind(1, file).step()) trackFolders.insert(ungrouped.integer(0));
                    continue;
                }
                if (!file || library::storedVersion(old, 1) != entry.version) derivedChanged = true;
                if (file && !entry.version.sameFile(library::storedVersion(old, 1))) {
                    db.prepare("UPDATE files SET available=0 WHERE id=?").bind(1, file).run();
                    file = 0;
                }
                folders.reset();
                folders.bind(1, key(entry.path.parent_path())).step();
                const int64_t folderId = folders.integer(0);
                bool sameAudio = false;
                if (!file) {
                    db.prepare("INSERT INTO "
                               "files(folder_id,root_id,path,kind,size,mtime,volume_serial,file_index,last_seen,created,"
                               "volume_key,identity_state,name,added) "
                               "VALUES(?,?,?,?,?,?,?,?,?,?,?,1,?,?)")
                        .bind(1, folderId)
                        .bind(2, root)
                        .bind(3, p)
                        .bind(4, entry.kind)
                        .bind(5, entry.version.size)
                        .bind(6, entry.version.mtime)
                        .bind(7, entry.version.volume)
                        .bind(8, entry.version.index)
                        .bind(9, generationIn(db))
                        .bind(10, entry.version.created)
                        .bind(11, entry.version.volumeKey)
                        .bind(12, utf8Of(entry.path.filename()))
                        // Added when a scan first puts it into the library, as recently added lists it, not when it
                        // was made on the disk; a move or a rewrite keeps the record's.
                        .bind(13, now())
                        .run();
                    file = db.lastInsertId();
                } else {
                    const auto stored = library::storedVersion(old, 1);
                    if (stored != entry.version) {
                        db.prepare("UPDATE files SET content_hash=NULL WHERE id=?").bind(1, file).run();
                        db.prepare("DELETE FROM file_checks WHERE file_id=?").bind(1, file).run();
                    }
                    sameAudio = stored.size == entry.version.size && stored.mtime == entry.version.mtime;
                    // A file changed on the disk is added again, as the scan reads it in again.
                    if (!sameAudio) {
                        report.edited++;
                        db.prepare("UPDATE files SET added=? WHERE id=?").bind(1, now()).bind(2, file).run();
                    }
                    db.prepare("UPDATE files SET size=?,mtime=?,last_seen=?,folder_id=?,root_id=?,"
                               "volume_serial=?,file_index=?,created=?,volume_key=?,name=? WHERE id=?")
                        .bind(1, entry.version.size)
                        .bind(2, entry.version.mtime)
                        .bind(3, generationIn(db))
                        .bind(4, folderId)
                        .bind(5, root)
                        .bind(6, entry.version.volume)
                        .bind(7, entry.version.index)
                        .bind(8, entry.version.created)
                        .bind(9, entry.version.volumeKey)
                        .bind(10, utf8Of(entry.path.filename()))
                        .bind(11, file)
                        .run();
                }
                present.insert(file);
                if (entry.digest)
                    db.prepare("UPDATE files SET content_hash=? WHERE id=?").bind(1, *entry.digest).bind(2, file).run();
                if (entry.metadata || entry.cueSheet) {
                    const auto& sheet = entry.metadata ? entry.metadata->cueSheet : *entry.cueSheet;
                    auto keep = db.prepare("UPDATE files SET cue_sheet=?1 WHERE id=?2 AND cue_sheet IS NOT ?1");
                    (sheet.empty() ? keep.bindNull(1) : keep.bind(1, sheet)).bind(2, file).run();
                    if (db.changes()) derivedChanged = true; // the file is cut, or whole again, when the scan ends
                }
                if (entry.rejected) db.prepare("DELETE FROM tracks WHERE file_id=?").bind(1, file).run();
                if (entry.rejected || entry.metadata) trackFolders.insert(folderId);
                if (entry.metadata) {
                    if (!names) names = loadLibraryNames(db);
                    writeMetadata(db, file, *entry.metadata, locale, *names, sameAudio);
                    report.updated++;
                }
            }
            if (!trackFolders.empty()) rebuildAlbums(db, root, trackFolders);
            if (derivedChanged) db.prepare("INSERT OR REPLACE INTO app_state(key,value) VALUES(?,1)").bind(1, derivedKey).run();
        });
    };
    while ((!pending.empty() || !active.empty()) && !token.cancelled()) {
        const auto turn = pace();
        const unsigned workers = turn == BackgroundPace::Full  ? store_.backgroundWorkers(BackgroundWork::Scan, idleWorkers)
                                 : turn == BackgroundPace::One ? 1u
                                                               : 0u;
        while (!pending.empty() && active.size() < workers) {
            auto work = std::move(pending.front());
            pending.pop_front();
            active.push_back(std::async(std::launch::async, [&, work = std::move(work)]() mutable {
                if (!work.fileWork) return list(work.path, token, network, listedIds);
                return readEntries(std::move(work), known, wide, pendingIdentity, knownHashes, reread, readAgain,
                                   lengthMarkedExact, token, pace);
            }));
        }
        if (active.empty()) { // playback is not ahead on this storage
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        const auto ready = std::find_if(active.begin(), active.end(), [](auto& job) {
            return job.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready;
        });
        if (ready == active.end()) {
            active.front().wait_for(std::chrono::milliseconds(10));
            continue;
        }
        auto listing = ready->get();
        active.erase(ready);
        complete = complete && listing.complete;
        if (listing.refused) refused.push_back(key(listing.path) + CAMEL_LIBRARY_SEPARATOR);
        if (listing.deferred) report.deferred.push_back(listing.path);
        if (!listing.error.empty()) {
            report.diagnostics.push_back(listing.error);
            ++unlistedFolders;
        }
        if (!listing.fileWork) {
            listedFolders.insert(key(listing.path));
            report.linksPassedOver += listing.links;
            report.onlineOnlyPassedOver += listing.onlineOnly;
            for (auto& kept : listing.keptOnline)
                if (kept.ends_with(CAMEL_LIBRARY_SEPARATOR))
                    refused.push_back(std::move(kept));
                else
                    keptOnline.insert(std::move(kept));
            submit([&token, root, folder = key(listing.path),
                    parent = listing.path == path ? std::string{} : key(listing.path.parent_path()),
                    name = listing.path == path ? rootName : utf8Of(listing.path.filename())](sqlite::Database& db) {
                if (token.cancelled()) return;
                db.prepare("INSERT INTO folders(root_id,path,parent_id,name) VALUES(?,?,(SELECT id FROM folders WHERE path=?),?) "
                           "ON CONFLICT(path) DO UPDATE SET root_id=excluded.root_id,parent_id=excluded.parent_id,"
                           "name=excluded.name WHERE root_id IS NOT excluded.root_id OR parent_id IS NOT "
                           "excluded.parent_id OR name IS NOT excluded.name")
                    .bind(1, root)
                    .bind(2, folder)
                    .bind(3, parent)
                    .bind(4, name)
                    .run();
            });
            for (auto& child : listing.children) pending.push_back(Listing{std::move(child)});
            found += int64_t(listing.files.size());
            store_.scanFound_ += int64_t(listing.files.size());
            for (size_t end = listing.files.size(); end > 0;) {
                const size_t begin = end > 64 ? end - 64 : 0;
                Listing work{listing.path};
                work.fileWork = true;
                for (size_t i = begin; i < end; ++i) work.files.push_back(std::move(listing.files[i]));
                pending.push_front(std::move(work));
                end = begin;
            }
            continue;
        }
        for (auto& entry : listing.files) {
            report.seen++;
            ++checked;
            ++store_.scanChecked_;
            if (!entry.error.empty()) {
                report.diagnostics.push_back(key(entry.path) + ": " + entry.error);
                ++unreadFiles;
            }
            batch.push_back(std::move(entry));
            if (batch.size() == 500) flush();
        }
    }
    for (auto& job : active) (void)job.get();
    flush();
    for (; !writes.empty(); writes.pop_front()) writes.front().get();
    report.online = true;
    if (const platform::FileHandle folder(path, platform::OpenFor::Listing); !folder) {
        report.online = false;
        report.rootError = folder.error();
        // What failed meanwhile failed with it: one line, not one for each file and folder (2,399 in a cut of a NAS).
        report.diagnostics = {"root became unavailable (" + std::to_string(report.rootError) + "): " + key(path) + "; " +
                              std::to_string(unreadFiles) + " files and " + std::to_string(unlistedFolders) +
                              " folders left unread"};
    }
    report.complete = complete && !token.cancelled() && report.online;
    // An empty folder where the storage was mounted is not the library: its files are away, not gone.
    const auto storageKey = "library_storage:" + std::to_string(root);
    const auto storage = partial ? std::string{} : platform::storageIdentity(path);
    if (!partial && report.complete && !report.seen && !known.empty()) {
        auto scanned = reader.prepare("SELECT value FROM app_state WHERE key=?");
        if (scanned.bind(1, storageKey).step() && scanned.text(0) != storage) {
            report.complete = false;
            report.diagnostics.push_back("no file found and another storage than before: " + key(path));
        }
    }
    auto links = report.linksPassedOver ? ", " + std::to_string(report.linksPassedOver) + " links passed over" : std::string{};
    if (report.onlineOnlyPassedOver)
        links += ", " + std::to_string(report.onlineOnlyPassedOver) + " cloud files online only passed over";
    if (!partial)
        log::info("library: %zu files read in %.1f s%s%s", report.seen, seconds(), report.complete ? "" : ", incomplete",
                  links.c_str());
    std::lock_guard crossRoot(store_.scanMutex_);
    finishing = true;
    ++store_.scanFinishing_;
    store_
        .write([&](sqlite::Database& db) {
            if (token.cancelled()) return;
            db.prepare("UPDATE roots SET online=? WHERE id=? AND online<>?")
                .bind(1, int64_t(report.online))
                .bind(2, root)
                .bind(3, int64_t(report.online))
                .run();
            if (report.complete) {
                const auto inRefused = [&](const std::string& path) {
                    return std::ranges::any_of(refused, [&](const std::string& folder) { return path.starts_with(folder); });
                };
                const auto markMissing = [&](sqlite::Statement& listed) {
                    std::vector<int64_t> missing;
                    while (listed.step())
                        if (!present.contains(listed.integer(0)) && !inRefused(listed.text(1)) &&
                            !keptOnline.contains(listed.text(1)))
                            missing.push_back(listed.integer(0));
                    auto mark = db.prepare("UPDATE files SET available=0 WHERE id=?");
                    for (const int64_t file : missing) {
                        mark.bind(1, file).run();
                        mark.reset();
                    }
                    derivedChanged = derivedChanged || !missing.empty();
                };
                if (!partial) {
                    // When the root was scanned is no change to its files, for the work that waits for one.
                    const bool filesWritten = store_.rowsWritten_.files;
                    db.prepare("UPDATE roots SET last_scan=? WHERE id=?").bind(1, now()).bind(2, root).run();
                    store_.rowsWritten_.files = filesWritten;
                    db.prepare("INSERT OR REPLACE INTO app_state(key,value) VALUES(?,?)")
                        .bind(1, storageKey)
                        .bind(2, storage)
                        .run();
                    db.prepare("DELETE FROM app_state WHERE key=?").bind(1, rereadKey).run();
                    db.prepare("INSERT INTO app_state(key,value) VALUES(?,?) ON CONFLICT(key) DO UPDATE SET value=excluded.value")
                        .bind(1, refusedKey)
                        .bind(2, std::string(CAMEL_VERSION_STRING))
                        .run();
                    db.prepare("DELETE FROM app_state WHERE key=?").bind(1, refusedFromKey).run();
                    auto listed = db.prepare("SELECT id,path FROM files WHERE root_id=? AND available=1 AND parent_id IS NULL");
                    listed.bind(1, root);
                    markMissing(listed);
                }
                // A path range over the unique files.path index selects a subtree without a LIKE pattern.
                for (const auto& folder : subtrees) {
                    const auto below = key(folder);
                    auto listed =
                        db.prepare("SELECT id,path FROM files WHERE root_id=? AND available=1 AND parent_id IS NULL AND "
                                   "path>?||'" CAMEL_LIBRARY_SEPARATOR "' AND path<?||'" CAMEL_LIBRARY_PAST_SEPARATOR "'");
                    listed.bind(1, root).bind(2, below).bind(3, below);
                    markMissing(listed);
                }
                std::vector<int64_t> added;
                auto pending = db.prepare("SELECT id FROM files WHERE root_id=? AND available=1 AND identity_state=1");
                pending.bind(1, root);
                while (pending.step()) added.push_back(pending.integer(0));
                derivedChanged = derivedChanged || !added.empty();
                report.moved = library::reconcileMoves(db, added);
                // The tracks of a file that went go with it.
                db.prepare("UPDATE files SET available=0 WHERE root_id=? AND available=1 AND parent_id IN "
                           "(SELECT id FROM files WHERE available=0)")
                    .bind(1, root)
                    .run();
                db.prepare("UPDATE files SET identity_state=0 WHERE root_id=? AND identity_state=1").bind(1, root).run();
                db.prepare("UPDATE files SET missing_since=? WHERE root_id=? AND available=0 AND missing_since IS NULL")
                    .bind(1, now())
                    .bind(2, root)
                    .run();
                if (!partial) {
                    db.exec("CREATE TEMP TABLE IF NOT EXISTS gone(id INTEGER PRIMARY KEY);"
                            "DELETE FROM temp.gone;");
                    db.prepare("INSERT INTO temp.gone SELECT id FROM files WHERE root_id=? AND available=0 AND missing_since<=?")
                        .bind(1, root)
                        .bind(2, now() - int64_t{kMissingDays} * 86400)
                        .run();
                    report.deleted = size_t(deleteGoneFiles(db));
                    derivedChanged = derivedChanged || report.deleted;
                    // A folder gone from the disk goes once no file, album or folder of the library is left in it, the
                    // deepest first.
                    std::vector<int64_t> gone;
                    auto folders = db.prepare("SELECT id,path FROM folders WHERE root_id=? ORDER BY length(path) DESC");
                    folders.bind(1, root);
                    while (folders.step())
                        if (!listedFolders.contains(folders.text(1)) && !inRefused(folders.text(1)))
                            gone.push_back(folders.integer(0));
                    auto drop = db.prepare("DELETE FROM folders WHERE id=?1 AND NOT EXISTS(SELECT 1 FROM files WHERE "
                                           "folder_id=?1) AND NOT EXISTS(SELECT 1 FROM albums WHERE folder_id=?1) AND NOT "
                                           "EXISTS(SELECT 1 FROM folders WHERE parent_id=?1)");
                    for (const int64_t folder : gone) {
                        drop.bind(1, folder).run();
                        drop.reset();
                    }
                }
                if (derivedChanged)
                    db.prepare("INSERT OR REPLACE INTO app_state(key,value) VALUES(?,1)").bind(1, derivedKey).run();
            }
        })
        .get();
    if (report.complete && derivedChanged) {
        // A folder scan changes only the albums of its folders, unless a move took a file from elsewhere: the whole root's
        // took 15 to 25 s on a library of 86,541 files, with the writer held.
        std::optional<std::set<int64_t>> scanned;
        auto db = store_.openReader();
        if (partial && !rebuildOwed && !report.moved) {
            scanned.emplace();
            auto folderRows =
                db.prepare("SELECT id FROM folders WHERE root_id=?1 AND (path=?2 OR (path>?2||'" CAMEL_LIBRARY_SEPARATOR
                           "' AND path<?2||'" CAMEL_LIBRARY_PAST_SEPARATOR "'))");
            for (const auto& folder : subtrees) {
                folderRows.reset();
                folderRows.bind(1, root).bind(2, key(folder));
                while (folderRows.step()) scanned->insert(folderRows.integer(0));
            }
        }
        // ponytail: files are cut when the scan ends, so a long first scan shows them whole until then; cutting per batch
        // would need moves of cut files reconciled first.
        const auto cuts = planCuts(db, root, scanned, token, report.diagnostics);
        store_
            .write([&](sqlite::Database& db) {
                if (token.cancelled()) return;
                log::info("library: rebuilding albums and names");
                if (!cuts.empty()) {
                    auto names = loadLibraryNames(db);
                    auto locale = db.prepare("SELECT value FROM app_state WHERE key='sort_locale'");
                    const std::string sortLocale = locale.step() ? locale.text(0) : "zh-TW";
                    for (const auto& cut : cuts) applyCut(db, cut, sortLocale, names);
                }
                rebuildAlbums(db, root, scanned);
                // Names learned late in the scan, and names gone with removed files, can change how earlier credits split.
                deriveLibraryNames(db, loadLibraryNames(db));
                db.prepare("DELETE FROM app_state WHERE key=?").bind(1, derivedKey).run();
                db.prepare("INSERT OR REPLACE INTO app_state(key,value) VALUES(?,?)")
                    .bind(1, groupingKey)
                    .bind(2, kAlbumGrouping)
                    .run();
            })
            .get();
    }
    if (report.deleted) {
        log::info("library: %zu files missing for %d days deleted", report.deleted, kMissingDays);
        store_.compact().get();
    }
    report.complete = report.complete && !token.cancelled();
    if (!partial) log::info("library: scan finished in %.1f s", seconds());
    return report;
}

void LibraryScanner::recordExactLength(int64_t file, uint32_t sampleRate, uint64_t frames) {
    store_.write([file, sampleRate, frames](sqlite::Database& db) {
        db.prepare("UPDATE tracks SET total_frames=?1,length_estimated=0 "
                   "WHERE file_id=?2 AND sample_rate=?3 AND (length_estimated=1 OR total_frames IS NOT ?1)")
            .bind(1, int64_t(frames))
            .bind(2, file)
            .bind(3, int64_t(sampleRate))
            .run();
    });
}

FingerprintReport LibraryScanner::fingerprint(int64_t root, const CancellationToken& request) {
    auto token = request.child();
    decltype(store_.jobs_)::iterator registration;
    {
        std::lock_guard jobsLock(store_.jobsMutex_);
        registration = store_.jobs_.emplace(root, token);
    }
    const ScopeExit unregister([&] {
        std::lock_guard jobsLock(store_.jobsMutex_);
        store_.jobs_.erase(registration);
    });
    FingerprintReport report;
    auto db = store_.openReader();
    auto rootRow = db.prepare("SELECT path FROM roots WHERE id=? AND removed IS NULL");
    if (!rootRow.bind(1, root).step()) return report;
    const auto pace = this->pace(pathFromUtf8(rootRow.text(0)));
    const bool network = isNetworkPath(pathFromUtf8(rootRow.text(0)));
    const bool seeking = library::diskTurns().seeks(pathFromUtf8(rootRow.text(0)));
    const auto backgroundBlocked = [this, pace] { return store_.activeScans_.load() != 0 || pace() == BackgroundPace::Wait; };
    rootRow.reset();
    if (token.cancelled() || backgroundBlocked()) return report;
    const platform::BackgroundMode background(platform::BackgroundMode::Ends::IfItBegan);
    struct PendingHash {
        int64_t id;
        std::string path;
        Version version;
    };
    std::vector<PendingHash> pending;
    {
        auto reader = store_.openReader();
        auto rows = reader.prepare("SELECT files.id,files.path,size,mtime,volume_serial,file_index,created,volume_key "
                                   "FROM files JOIN roots ON roots.id=files.root_id WHERE root_id=? AND available=1 "
                                   "AND (content_hash IS NULL OR length(content_hash)=32) AND identity_state<>2 "
                                   "AND files.kind<>'image' AND roots.online=1 AND roots.removed IS NULL");
        rows.bind(1, root);
        while (rows.step()) {
            if (token.cancelled() || backgroundBlocked()) return report;
            pending.push_back({rows.integer(0), rows.text(1), library::storedVersion(rows, 2)});
        }
    }
    // Fingerprints are saved a batch at a time: a write transaction per file made each one wait for a commit to disk,
    // about 7 files a second on a local disk. The files were already checked after hashing, so the write only compares
    // with the database: checking them again on the storage held every other write for one NAS round trip per file.
    std::vector<std::pair<const PendingHash*, std::vector<uint8_t>>> digests;
    bool stopped = false;
    const auto save = [&] {
        if (digests.empty()) return;
        store_
            .write([&](sqlite::Database& db) {
                if (token.cancelled() || backgroundBlocked()) {
                    stopped = true;
                    return;
                }
                auto current = db.prepare("SELECT path,size,mtime,volume_serial,file_index,created,volume_key FROM files "
                                          "WHERE id=? AND available=1 AND identity_state<>2 "
                                          "AND (content_hash IS NULL OR length(content_hash)=32)");
                auto update = db.prepare("UPDATE files SET content_hash=? WHERE id=?");
                for (const auto& [file, digest] : digests) {
                    try {
                        const bool unchanged = current.bind(1, file->id).step() && current.text(0) == file->path &&
                                               library::storedVersion(current, 1) == file->version;
                        current.reset();
                        if (!unchanged) continue;
                        update.bind(1, digest).bind(2, file->id).run();
                        update.reset();
                        report.hashed++;
                    } catch (const std::exception& e) {
                        current.reset();
                        report.diagnostics.push_back(file->path + ": " + e.what());
                    }
                }
            })
            .get();
        digests.clear();
    };
    // On a NAS each file mostly waits for network round trips (7.5 files a second one by one), so sixteen are hashed at
    // once there at High, as the scan reads them; four on a local disk; one while playback or covers share the time. A
    // lower speed set meanwhile stops the workers it leaves out after their file; a higher one adds them at the next batch.
    struct Result {
        std::optional<std::vector<uint8_t>> digest;
        std::string error;
    };
    constexpr size_t kBatch = 256;
    for (size_t first = 0; first < pending.size() && !stopped; first += kBatch) {
        stopped = token.cancelled() || backgroundBlocked();
        if (stopped) break;
        const size_t count = std::min(kBatch, pending.size() - first);
        std::vector<Result> results(count);
        std::atomic<size_t> next = 0;
        const unsigned high = network ? 16 : seeking ? 1 : 4;
        const auto allowed = [&] {
            return pace() != BackgroundPace::Full ? 1u : store_.backgroundWorkers(BackgroundWork::Fingerprints, high);
        };
        const unsigned threads = allowed();
        std::vector<std::future<void>> workers;
        workers.reserve(threads);
        for (unsigned i = 0; i < threads; ++i)
            workers.push_back(std::async(std::launch::async, [&, i] {
                const platform::BackgroundMode background(platform::BackgroundMode::Ends::IfItBegan);
                for (size_t at; (i == 0 || i < allowed()) && (at = next++) < count;) {
                    const auto& file = pending[first + at];
                    try {
                        const auto diskTurn = library::diskTurns().turn(pathFromUtf8(file.path));
                        results[at].digest = library::fileDigest(pathFromUtf8(file.path), file.version, token, backgroundBlocked);
                    } catch (const std::exception& e) {
                        results[at].error = e.what();
                    }
                }
            }));
        for (auto& worker : workers) worker.get();
        for (size_t at = 0; at < count; ++at) {
            if (!results[at].error.empty())
                report.diagnostics.push_back(pending[first + at].path + ": " + results[at].error);
            else if (results[at].digest)
                digests.emplace_back(&pending[first + at], std::move(*results[at].digest));
            else
                stopped = true; // cancelled, or playback or covers need the storage
        }
        save();
    }
    // Playback that needs the storage now does not make a pass that hashed everything incomplete: that pass would be
    // repeated every second, each time reading every file row.
    report.complete = !stopped && !token.cancelled() && report.diagnostics.empty();
    return report;
}

class LibraryMonitor::Impl {
public:
    Impl(LibraryStore& store, const Options& options)
        : store_(store), scanner_(store, options.coversShown, options.playback), options_(options) {
        if (options.offlineInterval.count() <= 0 || options.coalesce.count() < 0 || options.latestStart.count() < 0 ||
            options.pollInterval.count() < 0)
            throw std::invalid_argument("invalid library monitor interval");
        worker_ = std::jthread([this](const std::stop_token& stop) { run(stop); });
        fingerprints_ = std::jthread([this](const std::stop_token& stop) {
            // Each pass reads every file row; once every root is done, the next waits until files or roots change.
            std::optional<uint64_t> settled;
            while (!stop.stop_requested()) {
                try {
                    const auto version = store_.fileChanges();
                    std::vector<int64_t> ids;
                    if (version != settled) {
                        auto db = store_.openReader();
                        auto roots = db.prepare("SELECT id FROM roots WHERE removed IS NULL AND online=1");
                        while (roots.step()) ids.push_back(roots.integer(0));
                    }
                    bool complete = version != settled;
                    for (const auto id : ids) {
                        if (stop.stop_requested()) break;
                        // Files that failed are tried again once the library changes.
                        const auto report = scanner_.fingerprint(id, token_);
                        complete = (report.complete || !report.diagnostics.empty()) && complete;
                    }
                    if (complete) {
                        settled = version;
                        store_.caughtUp(BackgroundWork::Fingerprints);
                    }
                } catch (const std::exception& e) {
                    log::warn("library fingerprints: %s", e.what());
                }
                for (int i = 0; i < 20 && !stop.stop_requested(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        });
    }
    ~Impl() {
        cancel();
        worker_.join();
        fingerprints_.join();
    }

    void cancel() {
        worker_.request_stop();
        fingerprints_.request_stop();
        token_.cancel();
    }

    void refreshRoots() { refresh_ = true; }
    void rescanAll() { rescan_ = true; }
    // A folder just added scans at the scan speed, as the scan at the start does (OP-R134).
    void scanAdded(int64_t) { refresh_ = true; }
    void scanAll() { scanAll_ = true; }
    void scanFolder(int64_t root, const Path& folder) {
        std::lock_guard lock(userMutex_);
        folderRequests_.emplace_back(root, folder);
    }

private:
    struct Watch {
        explicit Watch(const Path& folder) : notifications(folder), root(folder) {}

        platform::FolderWatch notifications;
        Clock::time_point due, lastPoll;
        Clock::time_point waitingSince; // the first change the next scan waits for
        std::set<Path> deferred;        // folders to scan again once nothing plays from this storage
        bool unwatchable = false;       // its storage gives no change notifications, so it is only polled
        bool ignoreModified = false;
        bool watched = false;     // a whole scan has run since it was armed: what a later one finds changed was not named
        bool missesEdits = false; // a scan found an edit no notification named: polled at missedEditsPollInterval
        std::function<BackgroundPace()> pace;
        Path root;
        // Folders the notifications named since the last scan; a full scan when they cannot say (overflow, failure,
        // a change at the root itself, startup, polling).
        std::set<Path> changed;
        bool full = true;

        // A folder that is there (new, moved in, or changed because its contents did) is listed itself; a file lists the
        // folder holding it. What went away may have been a folder, so its own path is reconciled too.
        void collect(const std::vector<platform::FolderChange>& changes) {
            for (const auto& change : changes) {
                if (ignoreModified && change.kind == platform::FolderChangeKind::Modified) continue;
                const Path item = root / change.pathInFolder;
                const auto state =
                    change.kind == platform::FolderChangeKind::Gone ? platform::PathState{} : platform::stateOf(item);
                const Path folder = state.folder ? item : item.parent_path();
                if (!state.there) changed.insert(item);
                if (folder != root)
                    changed.insert(folder);
                else if (!kind(item).empty()) // a file the library reads, there or gone; others start no scan
                    full = true;
            }
        }

        // The changed folders without those inside another; empty for a full scan.
        std::vector<Path> take() {
            std::vector<Path> folders;
            if (!full)
                for (const auto& folder : changed)
                    if (folders.empty() || !contains(folders.back(), folder)) folders.push_back(folder);
            changed.clear();
            full = false;
            return folders;
        }
    };

    bool arm(Watch& watch) const { return !options_.refuseNotifications && watch.notifications.start(); }

    static std::string missedEditsKey(int64_t root) { return "library_missed_edits:" + std::to_string(root); }

    // An edit a whole scan finds while the storage was watched since the last one is one no notification named.
    void learnMissedEdits(int64_t root, Watch& watch, const ScanReport& report) {
        const bool missed = watch.watched && report.edited && !watch.unwatchable && !watch.missesEdits;
        watch.watched = !watch.unwatchable;
        if (!missed) return;
        watch.missesEdits = true;
        store_
            .write([&](sqlite::Database& db) {
                db.prepare("INSERT OR REPLACE INTO app_state(key,value) VALUES(?,1)").bind(1, missedEditsKey(root)).run();
            })
            .get();
        log::info("library: %s gave no notification of %zu edited file(s); it is scanned every %lld minutes",
                  key(watch.root).c_str(), report.edited,
                  (long long)std::chrono::duration_cast<std::chrono::minutes>(options_.missedEditsPollInterval).count());
    }

    void run(const std::stop_token& stop) {
        const platform::BackgroundMode background(platform::BackgroundMode::Ends::Always);
        std::map<int64_t, std::unique_ptr<Watch>> watches;
        // Each root scans on its own thread, so a long NAS scan neither delays other roots nor these checks.
        std::map<int64_t, std::future<ScanReport>> scans;
        std::map<int64_t, std::vector<Path>> taken; // the folders each running scan took; none for a whole one
        // A share that does not answer holds the check that it can be listed for the SMB timeout, so each root's check runs
        // on its own thread, and the other roots' notifications and scans go on meanwhile.
        struct Probe {
            Path path;
            bool wasOnline = false;
            std::future<bool> online;
        };
        std::map<int64_t, Probe> probes;
        std::set<int64_t> live;
        auto check = Clock::time_point{};
        while (!stop.stop_requested()) {
            try {
                const auto time = Clock::now();
                if (time >= check || refresh_.exchange(false)) {
                    check = time + options_.offlineInterval;
                    live.clear();
                    auto db = store_.openReader();
                    auto roots = db.prepare("SELECT id,path,online FROM roots WHERE removed IS NULL");
                    while (roots.step() && !stop.stop_requested()) {
                        const int64_t id = roots.integer(0);
                        live.insert(id);
                        if (probes.contains(id)) continue;
                        Path path = pathFromUtf8(roots.text(1));
                        auto online = std::async(std::launch::async, [this, path] {
                            return options_.reachable ? options_.reachable(path)
                                                      : bool(platform::FileHandle(path, platform::OpenFor::Listing));
                        });
                        probes.emplace(id, Probe{std::move(path), roots.integer(2) != 0, std::move(online)});
                    }
                    std::erase_if(watches, [&](const auto& pair) { return !live.contains(pair.first); });
                }
                for (auto it = probes.begin(); it != probes.end();) {
                    if (it->second.online.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                        ++it;
                        continue;
                    }
                    const int64_t id = it->first;
                    const Path path = std::move(it->second.path);
                    const bool wasOnline = it->second.wasOnline;
                    const bool online = it->second.online.get();
                    it = probes.erase(it);
                    if (!live.contains(id) || stop.stop_requested()) continue;
                    if (!online) {
                        watches.erase(id);
                        store_
                            .write([id](sqlite::Database& w) {
                                w.prepare("UPDATE roots SET online=0 WHERE id=? AND online<>0").bind(1, id).run();
                            })
                            .get();
                        continue;
                    }
                    // A first NAS scan can take hours or wait for playback; the root is browsable again meanwhile.
                    if (!wasOnline)
                        store_
                            .write([id](sqlite::Database& w) {
                                w.prepare("UPDATE roots SET online=1 WHERE id=?").bind(1, id).run();
                            })
                            .get();
                    if (!wasOnline || !watches.contains(id) ||
                        (options_.watchChanges && !watches.at(id)->notifications.started() && !watches.at(id)->unwatchable)) {
                        watches.erase(id);
                        auto watch = std::make_unique<Watch>(path);
                        watch->pace = scanner_.pace(path);
                        watch->ignoreModified = options_.ignoreModified;
                        auto reader = store_.openReader();
                        watch->missesEdits =
                            reader.prepare("SELECT 1 FROM app_state WHERE key=?").bind(1, missedEditsKey(id)).step();
                        if (options_.watchChanges) watch->unwatchable = !arm(*watch);
                        watch->due = time;
                        watch->lastPoll = time;
                        watches.emplace(id, std::move(watch));
                    }
                    auto& watch = *watches.at(id);
                    // A share's change notifications are unreliable, so it is also walked periodically, like Roon's
                    // rescan interval (4 hours by default there).
                    auto interval = isNetworkPath(path) ? options_.networkPollInterval : options_.pollInterval;
                    if (watch.missesEdits && options_.missedEditsPollInterval.count() &&
                        (!interval.count() || options_.missedEditsPollInterval < interval))
                        interval = options_.missedEditsPollInterval;
                    if (interval.count() && time - watch.lastPoll >= interval) {
                        watch.due = time;
                        watch.full = true;
                        watch.lastPoll = time;
                    }
                }
                const bool rescan = rescan_.exchange(false);
                // Scan now and Scan this folder start no second scan of a root that scans already.
                const bool everyRoot = scanAll_.exchange(false);
                std::vector<std::pair<int64_t, Path>> folderRequests;
                {
                    std::lock_guard lock(userMutex_);
                    folderRequests.swap(folderRequests_);
                    // A scan that has just ended counts as ended, though its entry goes later in this pass.
                    const auto scanning = [&](int64_t id) {
                        const auto scan = scans.find(id);
                        return scan != scans.end() && scan->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
                    };
                    for (const auto& [id, watch] : watches)
                        if (!scanning(id) &&
                            (everyRoot || std::ranges::any_of(folderRequests, [id](const auto& r) { return r.first == id; }))) {
                            watch->due = Clock::now();
                            if (everyRoot) watch->full = true;
                            for (const auto& [root, folder] : folderRequests)
                                if (root == id) watch->changed.insert(folder);
                            userRoots_.insert(id);
                        }
                }
                for (auto& [id, ptr] : watches) {
                    auto& watch = *ptr;
                    if (rescan) {
                        watch.due = Clock::now(), watch.full = true;
                        std::lock_guard lock(userMutex_);
                        userRoots_.insert(id);
                    }
                    if (!watch.deferred.empty() && watch.pace() == BackgroundPace::Full) {
                        watch.changed.merge(watch.deferred);
                        watch.deferred.clear();
                        watch.due = Clock::now();
                    }
                    if (const auto changes = watch.notifications.take()) {
                        const bool named = !changes->named.empty();
                        const bool wasFull = watch.full;
                        // Empty/overflowed buffers and failed notifications both require a full incremental scan.
                        if (named)
                            watch.collect(changes->named);
                        else
                            watch.full = true;
                        // A whole scan that notifications start finds what they named, not what they missed.
                        if (watch.full && !wasFull) watch.watched = false;
                        // A change to nothing the library reads leaves the watch with no folder to scan, and so no scan.
                        if ((watch.full || !watch.changed.empty()) && (watch.due == Clock::time_point{} || named)) {
                            const auto now = Clock::now();
                            if (watch.waitingSince == Clock::time_point{}) watch.waitingSince = now;
                            watch.due = std::min(now + options_.coalesce, watch.waitingSince + options_.latestStart);
                        }
                        // One that fails other than for too many changes will fail again: the storage is polled from then on.
                        // One that is not armed again is replaced at the next check that finds the storage there.
                        watch.unwatchable = !changes->canBeWatchedOn;
                        if (!watch.unwatchable) arm(watch);
                    }
                    if (watch.due != Clock::time_point{} && Clock::now() >= watch.due && !stop.stop_requested() &&
                        !scans.contains(id)) {
                        watch.due = {};
                        watch.waitingSince = {};
                        bool user = false;
                        {
                            std::lock_guard lock(userMutex_);
                            user = userRoots_.erase(id) > 0;
                        }
                        // A scan the user asked for runs at High, and the work following it until it catches up.
                        if (user) store_.userScanStarted();
                        taken[id] = watch.take();
                        scans.emplace(id, std::async(std::launch::async, [this, id, user, folders = taken[id]] {
                                          const ScopeExit ended([this, user] {
                                              if (user) store_.userScanEnded();
                                          });
                                          const platform::BackgroundMode background(platform::BackgroundMode::Ends::Always);
                                          return scanner_.scan(id, token_, folders);
                                      }));
                    }
                }
                for (auto it = scans.begin(); it != scans.end();) {
                    if (it->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                        ++it;
                        continue;
                    }
                    const auto id = it->first;
                    auto job = std::move(it->second);
                    it = scans.erase(it);
                    const auto folders = std::exchange(taken[id], {});
                    const auto watch = watches.find(id);
                    // The folders of a scan that did not complete are scanned again at the next check, not left to the
                    // poll; a whole scan is left to it, as a folder that cannot be listed would rescan the whole storage.
                    const auto again = [&] {
                        if (watch == watches.end() || folders.empty() || stop.stop_requested()) return;
                        watch->second->changed.insert(folders.begin(), folders.end());
                        if (watch->second->due == Clock::time_point{})
                            watch->second->due = Clock::now() + options_.offlineInterval;
                    };
                    try {
                        const auto report = job.get();
                        // A whole scan replaces what was left from before; one of some folders adds to it.
                        if (watch != watches.end()) {
                            auto& deferred = watch->second->deferred;
                            if (folders.empty()) deferred.clear();
                            deferred.insert(report.deferred.begin(), report.deferred.end());
                            if (folders.empty() && report.complete) learnMissedEdits(id, *watch->second, report);
                        }
                        if (!report.complete) again();
                        for (const auto& diagnostic : report.diagnostics) log::warn("library: %s", diagnostic.c_str());
                    } catch (const std::exception& e) {
                        again();
                        log::warn("library scan: %s", e.what());
                    }
                }
            } catch (const std::exception& e) {
                log::warn("library monitor: %s", e.what());
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

    LibraryStore& store_;
    LibraryScanner scanner_;
    Options options_;
    CancellationToken token_;
    std::atomic<bool> refresh_ = false;
    std::atomic<bool> rescan_ = false;
    std::mutex userMutex_;
    std::set<int64_t> userRoots_; // roots whose next scan the user asked for
    std::vector<std::pair<int64_t, Path>> folderRequests_;
    std::atomic<bool> scanAll_ = false;
    std::jthread worker_;
    std::jthread fingerprints_;
};

LibraryMonitor::LibraryMonitor(LibraryStore& store) : LibraryMonitor(store, Options{}) {}
LibraryMonitor::LibraryMonitor(LibraryStore& store, const Options& options) : impl_(std::make_unique<Impl>(store, options)) {}
LibraryMonitor::~LibraryMonitor() = default;

void LibraryMonitor::cancel() {
    impl_->cancel();
}
void LibraryMonitor::refreshRoots() {
    impl_->refreshRoots();
}
void LibraryMonitor::rescanAll() {
    impl_->rescanAll();
}
void LibraryMonitor::scanAdded(int64_t root) {
    impl_->scanAdded(root);
}
void LibraryMonitor::scanAll() {
    impl_->scanAll();
}
void LibraryMonitor::scanFolder(int64_t root, const std::filesystem::path& folder) {
    impl_->scanFolder(root, folder);
}

int64_t libraryDeletions(sqlite::Database& db) {
    return db.scalar("SELECT value FROM app_state WHERE key='library_deletions'").value_or(0);
}

void requestMetadataReread(LibraryStore& store) {
    store
        .write([](sqlite::Database& db) {
            db.exec("INSERT OR REPLACE INTO app_state(key,value) "
                    "SELECT 'library_reread:'||id,1 FROM roots WHERE removed IS NULL");
        })
        .get();
}

} // namespace camel::server
