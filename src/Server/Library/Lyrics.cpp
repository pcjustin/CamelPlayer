// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Library/Lyrics.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <optional>
#include <vector>

#include "Engine/decode/FormatProbe.h"
#include "Server/Library/FileTags.h"
#include "Server/Library/LegacyText.h"

namespace camel::server {

namespace {

std::string_view trimmed(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

std::optional<uint32_t> number(std::string_view digits) {
    if (digits.empty() || digits.size() > 6) return std::nullopt;
    uint32_t value = 0;
    for (const char c : digits) {
        if (c < '0' || c > '9') return std::nullopt;
        value = value * 10 + uint32_t(c - '0');
    }
    return value;
}

// "mm:ss", "mm:ss.xx", "mm:ss.xxx" or "mm:ss:xx", in milliseconds.
std::optional<uint32_t> stamp(std::string_view s) {
    const size_t colon = s.find(':');
    if (colon == std::string_view::npos) return std::nullopt;
    const auto minutes = number(s.substr(0, colon));
    std::string_view rest = s.substr(colon + 1);
    const size_t dot = rest.find_first_of(".:");
    const auto seconds = number(rest.substr(0, dot));
    if (!minutes || !seconds || *seconds >= 60) return std::nullopt;
    uint32_t ms = (*minutes * 60 + *seconds) * 1000;
    if (dot != std::string_view::npos) {
        const std::string_view fraction = rest.substr(dot + 1);
        const auto part = number(fraction);
        if (!part || fraction.size() > 3) return std::nullopt;
        ms += fraction.size() == 1 ? *part * 100 : fraction.size() == 2 ? *part * 10 : *part;
    }
    return ms;
}

bool isTag(std::string_view s) {
    const size_t colon = s.find(':');
    return colon != std::string_view::npos && colon > 0 &&
           std::all_of(s.begin(), s.begin() + std::ptrdiff_t(colon), [](char c) { return std::isalpha(uint8_t(c)) != 0; });
}

void add(std::vector<Lyrics>& found, Lyrics lyrics) {
    if (!lyrics.lines.empty()) found.push_back(std::move(lyrics));
}

std::string readText(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return utf8FromText({std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()});
}

// Synced lyrics in an ID3 SYLT frame, when timed in milliseconds.
Lyrics synchronizedFrame(const TimedLyrics& frame) {
    Lyrics lyrics;
    if (!frame.inMilliseconds) return lyrics;
    lyrics.synced = true;
    for (const auto& [time, text] : frame.lines) {
        std::string line(trimmed(text));
        if (!line.empty()) lyrics.lines.push_back({time, std::move(line)});
    }
    std::ranges::stable_sort(lyrics.lines, {}, [](const LyricLine& l) { return *l.ms; });
    return lyrics;
}

std::vector<Lyrics> embedded(const std::filesystem::path& file) {
    std::vector<Lyrics> found;
    std::optional<FileTags> tags;
    try {
        tags = readFileTags(file, audio::probeFormat(file), false);
    } catch (const std::exception&) {
        return found;
    }
    if (!tags) return found;
    for (const char* key : {"LYRICS", "UNSYNCEDLYRICS"})
        for (const auto& value : tagValues(tags->properties, key)) add(found, parseLrc(value));
    for (const auto& frame : tags->timedLyrics) add(found, synchronizedFrame(frame));
    return found;
}

} // namespace

Lyrics parseLrc(std::string_view text) {
    Lyrics synced{true, {}}, plain;
    int32_t offset = 0;
    bool anyStamp = false;
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    while (!text.empty()) {
        const size_t end = text.find('\n');
        std::string_view line = trimmed(text.substr(0, end));
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
        std::vector<uint32_t> stamps;
        bool tag = false;
        while (line.starts_with('[')) {
            const size_t close = line.find(']');
            if (close == std::string_view::npos) break;
            const std::string_view inside = line.substr(1, close - 1);
            if (const auto at = stamp(inside)) {
                stamps.push_back(*at);
            } else if (isTag(inside)) {
                tag = true;
                if (inside.starts_with("offset:")) {
                    std::string_view value = trimmed(inside.substr(7));
                    const bool negative = value.starts_with('-');
                    if (negative || value.starts_with('+')) value.remove_prefix(1);
                    if (const auto ms = number(value)) offset = negative ? -int32_t(*ms) : int32_t(*ms);
                }
            } else {
                break;
            }
            line = trimmed(line.substr(close + 1));
        }
        if (!stamps.empty()) {
            anyStamp = true;
            if (!line.empty())
                for (const uint32_t at : stamps) synced.lines.push_back({at, std::string(line)});
        } else if (!tag && !line.empty()) {
            plain.lines.push_back({std::nullopt, std::string(line)});
        }
    }
    if (!anyStamp) return plain;
    // A positive offset shows the lyrics sooner.
    for (auto& line : synced.lines) line.ms = uint32_t(std::max<int64_t>(0, int64_t(line.ms.value_or(0)) - offset));
    std::ranges::stable_sort(synced.lines, {}, [](const LyricLine& l) { return *l.ms; });
    return synced;
}

Lyrics readLyrics(const std::filesystem::path& file) {
    std::vector<Lyrics> found;
    try {
        auto lrc = file;
        lrc.replace_extension(L".lrc");
        std::error_code error;
        if (std::filesystem::is_regular_file(lrc, error)) add(found, parseLrc(readText(lrc)));
        const auto inFile = embedded(file);
        found.insert(found.end(), inFile.begin(), inFile.end());
    } catch (const std::exception&) {
        return {};
    }
    const auto synced = std::ranges::find_if(found, &Lyrics::synced);
    if (synced != found.end()) return *synced;
    return found.empty() ? Lyrics{} : found.front();
}

std::optional<size_t> lyricLineAt(const Lyrics& lyrics, uint32_t ms) {
    if (!lyrics.synced) return std::nullopt;
    const auto after = std::ranges::upper_bound(lyrics.lines, ms, {}, [](const LyricLine& l) { return *l.ms; });
    if (after == lyrics.lines.begin()) return std::nullopt;
    const uint32_t at = std::prev(after)->ms.value_or(0);
    return size_t(std::ranges::lower_bound(lyrics.lines, at, {}, [](const LyricLine& l) { return *l.ms; }) -
                  lyrics.lines.begin());
}

} // namespace camel::server
