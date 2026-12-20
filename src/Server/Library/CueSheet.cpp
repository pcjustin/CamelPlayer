// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Library/CueSheet.h"

#include <algorithm>
#include <cctype>
#include <charconv>

namespace camel::server {
namespace {

constexpr std::string_view kBlank = " \t\r";

std::string_view trimmed(std::string_view text) {
    const auto first = text.find_first_not_of(kBlank);
    return first == std::string_view::npos ? std::string_view{} : text.substr(first, text.find_last_not_of(kBlank) - first + 1);
}

// Takes the first word off `line`, in capitals.
std::string word(std::string_view& line) {
    line = trimmed(line);
    const auto end = std::min(line.find_first_of(kBlank), line.size());
    std::string out(line.substr(0, end));
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    line = trimmed(line.substr(end));
    return out;
}

// To the last quote, as titles quote in turn, or the whole text when it has none.
std::string value(std::string_view text) {
    if (!text.starts_with('"')) return std::string(text);
    const auto last = text.rfind('"');
    return std::string(trimmed(text.substr(1, last ? last - 1 : std::string_view::npos)));
}

// The name in `FILE "name" WAVE`, which need not be quoted.
std::string fileName(std::string_view text) {
    if (text.starts_with('"')) return value(text);
    const auto type = text.find_last_of(kBlank);
    return std::string(trimmed(text.substr(0, type)));
}

std::optional<uint64_t> number(std::string_view text) {
    uint64_t out = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), out);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() ? std::optional(out) : std::nullopt;
}

// mm:ss:ff in 75ths of a second.
std::optional<uint64_t> time75(std::string_view text) {
    const auto a = text.find(':'), b = text.rfind(':');
    if (a == std::string_view::npos || a == b) return std::nullopt;
    const auto minutes = number(text.substr(0, a)), seconds = number(text.substr(a + 1, b - a - 1)),
               frames = number(text.substr(b + 1));
    if (!minutes || !seconds || !frames || *minutes > 100'000 || *seconds >= 60 || *frames >= 75) return std::nullopt;
    return (*minutes * 60 + *seconds) * 75 + *frames;
}

uint64_t big64(const uint8_t* bytes) {
    uint64_t out = 0;
    for (int i = 0; i < 8; ++i) out = (out << 8) | bytes[i];
    return out;
}

} // namespace

CueSheet parseCue(std::string_view text) {
    CueSheet sheet;
    std::optional<CueTrack> track; // until its INDEX 01, which a sheet may give after the next FILE
    CueTags* tags = &sheet.tags;
    while (!text.empty()) {
        const auto end = std::min(text.find('\n'), text.size());
        auto line = text.substr(0, end);
        text.remove_prefix(std::min(end + 1, text.size()));
        auto command = word(line);
        const bool inTrack = tags != &sheet.tags;
        if (command == "REM") {
            command = word(line);
            static constexpr std::string_view kKept[] = {"GENRE", "DATE", "COMPOSER", "DISCNUMBER", "TOTALDISCS"};
            if (std::ranges::count(kKept, command) || command.starts_with("REPLAYGAIN_"))
                if (auto given = value(line); !given.empty()) (*tags)[command] = std::move(given);
        } else if (command == "TITLE" || command == "PERFORMER" || command == "SONGWRITER") {
            const char* name = command == "SONGWRITER" ? "COMPOSER"
                               : command == "TITLE"    ? (inTrack ? "TITLE" : "ALBUM")
                                                       : (inTrack ? "ARTIST" : "ALBUMARTIST");
            if (auto given = value(line); !given.empty()) (*tags)[name] = std::move(given);
        } else if (command == "FILE") {
            sheet.files.push_back(fileName(line));
        } else if (command == "TRACK") {
            const auto given = number(word(line));
            track.emplace();
            track->number = given && *given < 1000 ? int(*given) : 0;
            track->audio = word(line) == "AUDIO";
            tags = &track->tags;
        } else if (command == "INDEX" && track && number(word(line)) == 1 && !sheet.files.empty()) {
            const bool frames = line.starts_with('@');
            const auto start = frames ? number(line.substr(1)) : time75(line);
            if (!start || track->number < 1) continue;
            track->file = sheet.files.size() - 1;
            track->start = *start;
            track->startInFrames = frames;
            sheet.tracks.push_back(*std::move(track));
            track.reset();
            tags = &sheet.tracks.back().tags;
        }
    }
    return sheet;
}

std::string cueTextOfFlacBlock(const std::vector<uint8_t>& block) {
    constexpr size_t kHeader = 396, kTrack = 36, kIndex = 12;
    if (block.size() < kHeader) return {};
    std::string out;
    size_t at = kHeader;
    for (int left = block[kHeader - 1]; left > 0 && at + kTrack <= block.size(); --left) {
        const uint8_t* track = block.data() + at;
        const int number = track[8], indexes = track[kTrack - 1];
        const bool audio = !(track[21] & 0x80);
        at += kTrack;
        if (at + size_t(indexes) * kIndex > block.size()) return {};
        for (int i = 0; i < indexes; ++i, at += kIndex)
            if (block[at + 8] == 1 && number >= 1 && number <= 99)
                out += "TRACK " + std::to_string(number) + (audio ? " AUDIO" : " DATA") + "\nINDEX 01 @" +
                       std::to_string(big64(track) + big64(block.data() + at)) + "\n";
    }
    return out.empty() ? out : "FILE \"\" FLAC\n" + out;
}

std::vector<CuePart> cueParts(const CueSheet& sheet, size_t file, uint32_t sampleRate, uint64_t frames) {
    std::vector<CuePart> parts;
    for (const auto& track : sheet.tracks) {
        if (track.file != file) continue;
        const uint64_t first = track.startInFrames ? track.start : (track.start * sampleRate + 37) / 75;
        if ((frames && first >= frames) ||
            (!parts.empty() && (first <= parts.back().first || track.number <= parts.back().track->number)))
            return {};
        if (!parts.empty()) parts.back().end = first;
        parts.push_back({&track, first, std::nullopt});
    }
    std::erase_if(parts, [](const CuePart& part) { return !part.track->audio; });
    return parts;
}

} // namespace camel::server
