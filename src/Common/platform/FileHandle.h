// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>

#include "Common/platform/SystemError.h"

namespace camel::platform {

enum class OpenFor : uint8_t { Attributes, Listing, Reading, SequentialReading, ScatteredReading };
enum class Links : uint8_t { Followed, OpenedThemselves };

class FileHandle {
public:
    FileHandle(const std::filesystem::path& path, OpenFor purpose, Links links = Links::Followed);
    ~FileHandle();
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;

    explicit operator bool() const { return native_ != kNone; }
    SystemError error() const { return error_; }
    intptr_t native() const { return native_; }

    std::optional<uint64_t> size() const;
    std::optional<std::filesystem::path> finalPath() const;
    bool seek(uint64_t offset) const;
    std::optional<size_t> read(void* buffer, size_t size) const;
    std::optional<size_t> readAt(uint64_t offset, void* buffer, size_t size) const;

private:
    static constexpr intptr_t kNone = -1;

    intptr_t native_;
    SystemError error_;
};

} // namespace camel::platform
