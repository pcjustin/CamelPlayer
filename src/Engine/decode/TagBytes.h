// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "Common/AudioFormat.h"

namespace camel::audio {

std::optional<std::vector<uint8_t>> tagBytes(const std::filesystem::path& path, AudioFormat format, bool pictures,
                                             const std::function<bool(size_t)>& allowed = {});
std::optional<std::vector<uint8_t>> tagBytes(std::span<const uint8_t> file, AudioFormat format, bool pictures);

} // namespace camel::audio
