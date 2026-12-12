// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Files.h"

#include <copyfile.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>

namespace camel::platform {

namespace {

int openFile(const std::filesystem::path& file, int flags) {
    int opened = -1;
    do opened = open(file.c_str(), flags | O_CLOEXEC);
    while (opened < 0 && errno == EINTR);
    return opened;
}

bool flushed(int file) {
    return fcntl(file, F_FULLFSYNC) == 0 || fsync(file) == 0;
}

std::optional<SystemError> lastError() {
    return SystemError(errno);
}

int tellProgress(int what, int stage, copyfile_state_t state, const char*, const char*, void* progress) {
    const auto& tell = *static_cast<const std::function<void(uint64_t)>*>(progress);
    off_t copied = 0;
    if (tell && what == COPYFILE_COPY_DATA && stage == COPYFILE_PROGRESS &&
        copyfile_state_get(state, COPYFILE_STATE_COPIED, &copied) == 0)
        tell(uint64_t(copied));
    return COPYFILE_CONTINUE;
}

bool readWhole(int file, const FilePiece& piece) {
    size_t got = 0;
    while (got < piece.bytes.size()) {
        const ssize_t now = pread(file, piece.bytes.data() + got, piece.bytes.size() - got, off_t(piece.offset + got));
        if (now < 0 && errno == EINTR) continue;
        if (now <= 0) return false;
        got += size_t(now);
    }
    return true;
}

} // namespace

PathState stateOf(const std::filesystem::path& path) {
    struct stat info{};
    if (stat(path.c_str(), &info) != 0) return {false, false, SystemError(errno)};
    return {true, S_ISDIR(info.st_mode), 0};
}

SizeAndTime sizeAndTimeOf(const std::filesystem::path& file) {
    struct stat info{};
    if (stat(file.c_str(), &info) != 0) return {0, 0, SystemError(errno)};
    return {uint64_t(info.st_size), info.st_mtimespec.tv_sec, 0};
}

std::optional<SystemError> flushToDisk(const std::filesystem::path& file) {
    const int written = openFile(file, O_WRONLY);
    if (written < 0) return lastError();
    const bool ok = flushed(written);
    const int error = errno;
    close(written);
    if (!ok) return SystemError(error);
    return std::nullopt;
}

std::optional<SystemError> replaceFile(const std::filesystem::path& from, const std::filesystem::path& to) {
    if (rename(from.c_str(), to.c_str()) != 0) return lastError();
    return std::nullopt;
}

// The rename itself reaches the disk once the folder now naming the file does.
std::optional<SystemError> replaceFileOnDisk(const std::filesystem::path& from, const std::filesystem::path& to) {
    if (const auto error = replaceFile(from, to)) return error;
    const int folder = openFile(to.parent_path().empty() ? "." : to.parent_path(), O_RDONLY);
    if (folder < 0) return lastError();
    const bool ok = flushed(folder);
    const int error = errno;
    close(folder);
    if (!ok) return SystemError(error);
    return std::nullopt;
}

std::optional<SystemError> moveToFreeName(const std::filesystem::path& from, const std::filesystem::path& to) {
    if (renamex_np(from.c_str(), to.c_str(), RENAME_EXCL) != 0) return lastError();
    return std::nullopt;
}

std::optional<SystemError> copyToNewFile(const std::filesystem::path& from, const std::filesystem::path& to,
                                         const std::function<void(uint64_t bytesCopied)>& progress) {
    copyfile_state_t state = copyfile_state_alloc();
    copyfile_state_set(state, COPYFILE_STATE_STATUS_CB, reinterpret_cast<const void*>(&tellProgress));
    copyfile_state_set(state, COPYFILE_STATE_STATUS_CTX, &progress);
    const int result = copyfile(from.c_str(), to.c_str(), state, COPYFILE_ALL | COPYFILE_EXCL);
    const int error = errno;
    copyfile_state_free(state);
    if (result == 0) return std::nullopt;
    if (error != EEXIST) unlink(to.c_str());
    return SystemError(error);
}

std::FILE* openToRead(const std::filesystem::path& file) {
    return std::fopen(file.c_str(), "rb");
}

std::FILE* openToWriteAnew(const std::filesystem::path& file) {
    return std::fopen(file.c_str(), "w+b");
}

std::FILE* openToWriteAnewWhileOthersRead(const std::filesystem::path& file) {
    return std::fopen(file.c_str(), "wb");
}

bool seekIn(std::FILE* file, int64_t offset, int origin) {
    return fseeko(file, off_t(offset), origin) == 0;
}

int64_t positionIn(std::FILE* file) {
    return ftello(file);
}

// Every piece is asked of the disk before the first is waited for, so their reads can overlap as on Windows.
void readPiecesAtOnce(const std::filesystem::path& file, std::span<FilePiece> pieces) {
    const int opened = openFile(file, O_RDONLY);
    if (opened < 0) return;
    for (const auto& piece : pieces) {
        radvisory ahead{.ra_offset = off_t(piece.offset), .ra_count = int(std::min<size_t>(piece.bytes.size(), INT_MAX))};
        fcntl(opened, F_RDADVISE, &ahead);
    }
    for (auto& piece : pieces) piece.readWhole = readWhole(opened, piece);
    close(opened);
}

} // namespace camel::platform
