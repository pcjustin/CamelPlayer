// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>

#include "Common/platform/SystemError.h"

namespace camel::platform {

struct PathState {
    bool there = false;
    bool folder = false;
    SystemError error = 0;
};
PathState stateOf(const std::filesystem::path& path);

struct SizeAndTime {
    uint64_t size = 0;
    int64_t modifiedUnixSeconds = 0;
    SystemError error = 0;
};
SizeAndTime sizeAndTimeOf(const std::filesystem::path& file);

std::optional<SystemError> flushToDisk(const std::filesystem::path& file);
std::optional<SystemError> replaceFile(const std::filesystem::path& from, const std::filesystem::path& to);
std::optional<SystemError> replaceFileOnDisk(const std::filesystem::path& from, const std::filesystem::path& to);
std::optional<SystemError> moveToFreeName(const std::filesystem::path& from, const std::filesystem::path& to);
std::optional<SystemError> copyToNewFile(const std::filesystem::path& from, const std::filesystem::path& to,
                                         const std::function<void(uint64_t bytesCopied)>& progress);

std::FILE* openToRead(const std::filesystem::path& file);
std::FILE* openToWriteAnew(const std::filesystem::path& file);
// Write-only, emptied first; others may read it while it is written.
std::FILE* openToWriteAnewWhileOthersRead(const std::filesystem::path& file);
bool seekIn(std::FILE* file, int64_t offset, int origin);
int64_t positionIn(std::FILE* file);

struct FilePiece {
    uint64_t offset = 0;
    std::span<uint8_t> bytes;
    bool readWhole = false;
};
void readPiecesAtOnce(const std::filesystem::path& file, std::span<FilePiece> pieces);

} // namespace camel::platform
