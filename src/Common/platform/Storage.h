// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace camel::platform {

// Whether the local drive holding `path` incurs a seek penalty, as a hard disk does and an SSD does not, by what the
// system reports for it. False for a network share and for a drive that cannot be asked.
bool hasSeekPenalty(const std::filesystem::path& path);

bool isOnNetwork(const std::filesystem::path& path);
bool isSpelledOnNetwork(const std::filesystem::path& path);
std::filesystem::path networkServerOf(const std::filesystem::path& path);

std::string storageIdentity(const std::filesystem::path& path);
std::string volumeLabel(const std::filesystem::path& root);

std::optional<double> uncachedBytesPerSecond(const std::filesystem::path& file, uint64_t offset, uint64_t bytes);
// Makes the system forget the file's cached contents, so the next read comes from its disk or share. For measurements.
void dropFromCache(const std::filesystem::path& file);

} // namespace camel::platform
