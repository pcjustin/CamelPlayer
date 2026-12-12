// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/FileHandle.h"

#include <fcntl.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>

namespace camel::platform {

namespace {

intptr_t open(const std::filesystem::path& path, OpenFor purpose, Links links) {
    const int linkFlag = links == Links::OpenedThemselves ? O_SYMLINK : 0;
    int file = -1;
    do file = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | linkFlag);
    while (file < 0 && errno == EINTR);
    if (file >= 0 && purpose == OpenFor::ScatteredReading) fcntl(file, F_RDAHEAD, 0);
    return file;
}

int fdOf(const FileHandle& file) {
    return int(file.native());
}

} // namespace

FileHandle::FileHandle(const std::filesystem::path& path, OpenFor purpose, Links links)
    : native_(open(path, purpose, links)), error_(native_ == kNone ? SystemError(errno) : 0) {}

FileHandle::~FileHandle() {
    if (*this) close(fdOf(*this));
}

std::optional<uint64_t> FileHandle::size() const {
    struct stat info{};
    if (!*this || fstat(fdOf(*this), &info) != 0) return std::nullopt;
    return uint64_t(info.st_size);
}

std::optional<std::filesystem::path> FileHandle::finalPath() const {
    char text[MAXPATHLEN]{};
    if (fcntl(fdOf(*this), F_GETPATH, text) != 0) return std::nullopt;
    return std::filesystem::path(text);
}

bool FileHandle::seek(uint64_t offset) const {
    return lseek(fdOf(*this), off_t(offset), SEEK_SET) >= 0;
}

std::optional<size_t> FileHandle::read(void* buffer, size_t size) const {
    size_t got = 0;
    while (got < size) {
        const ssize_t now = ::read(fdOf(*this), static_cast<char*>(buffer) + got, size - got);
        if (now < 0 && errno == EINTR) continue;
        if (now < 0) return std::nullopt;
        if (now == 0) break;
        got += size_t(now);
    }
    return got;
}

std::optional<size_t> FileHandle::readAt(uint64_t offset, void* buffer, size_t size) const {
    return seek(offset) ? read(buffer, size) : std::nullopt;
}

} // namespace camel::platform
