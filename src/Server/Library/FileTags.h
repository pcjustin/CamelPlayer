// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "Common/AudioFormat.h"
#include "Server/Api/ServerApi.h"

namespace camel::server {

using TagProperties = std::map<std::string, std::vector<std::string>>;

struct EmbeddedPicture {
    std::optional<uint8_t> type;
    std::vector<uint8_t> bytes;
    bool operator==(const EmbeddedPicture&) const = default;
};

struct TimedLyrics {
    bool inMilliseconds = false;
    std::vector<std::pair<uint32_t, std::string>> lines;
    bool operator==(const TimedLyrics&) const = default;
};

struct FileTags {
    TagProperties properties;
    std::vector<FileTagSection> sections;
    bool picture = false;
    std::vector<EmbeddedPicture> pictures;
    std::vector<TimedLyrics> timedLyrics;
    uint32_t bitrateKbps = 0;
    bool operator==(const FileTags&) const = default;
};

std::optional<FileTags> readFileTags(const std::filesystem::path& path, audio::AudioFormat format, bool pictures);

} // namespace camel::server
