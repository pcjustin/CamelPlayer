// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/TrackPart.h"

#include <charconv>
#include <cstdio>

#include "Common/platform/Paths.h"

namespace camel {

std::filesystem::path TrackPart::path() const {
    char name[96];
    const auto last = end ? std::to_string(*end) : std::string{};
    snprintf(name, sizeof(name), "#%02d@%llu-%s~%llu", number, static_cast<unsigned long long>(first), last.c_str(),
             static_cast<unsigned long long>(fileFrames));
    return file / name;
}

std::optional<TrackPart> trackPart(const std::filesystem::path& path) {
    const auto name = path.filename();
    if (name.empty() || name.native().front() != '#') return std::nullopt;
    const auto text = utf8Of(name);
    const char *at = text.data() + 1, *const end = text.data() + text.size();
    const auto number = [&](auto& value) {
        const auto parsed = std::from_chars(at, end, value);
        at = parsed.ptr;
        return parsed.ec == std::errc{};
    };
    const auto sign = [&](char c) {
        if (at == end || *at != c) return false;
        ++at;
        return true;
    };
    TrackPart part;
    uint64_t last = 0;
    if (!number(part.number) || part.number < 1 || !sign('@') || !number(part.first) || !sign('-')) return std::nullopt;
    if (number(last)) part.end = last;
    if (!sign('~') || !number(part.fileFrames) || at != end || (part.end && *part.end <= part.first)) return std::nullopt;
    part.file = path.parent_path();
    return part;
}

std::filesystem::path audioFileOf(const std::filesystem::path& path) {
    const auto part = trackPart(path);
    return part ? part->file : path;
}

} // namespace camel
