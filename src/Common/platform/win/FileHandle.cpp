// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/FileHandle.h"

#include <windows.h>

#include <string>

#include "Common/platform/win/WideText.h"

namespace camel::platform {

namespace {

struct Opening {
    DWORD access;
    DWORD flags;
};

Opening openingFor(OpenFor purpose) {
    switch (purpose) {
    case OpenFor::Attributes:
        return {FILE_READ_ATTRIBUTES, FILE_FLAG_BACKUP_SEMANTICS};
    case OpenFor::Listing:
        return {FILE_LIST_DIRECTORY, FILE_FLAG_BACKUP_SEMANTICS};
    case OpenFor::SequentialReading:
        return {GENERIC_READ, FILE_FLAG_SEQUENTIAL_SCAN};
    case OpenFor::ScatteredReading:
        return {GENERIC_READ, FILE_FLAG_RANDOM_ACCESS};
    case OpenFor::Reading:
        break;
    }
    return {GENERIC_READ, FILE_ATTRIBUTE_NORMAL};
}

intptr_t open(const std::filesystem::path& path, const Opening& opening, Links links) {
    const DWORD linkFlag = links == Links::OpenedThemselves ? FILE_FLAG_OPEN_REPARSE_POINT : 0;
    return reinterpret_cast<intptr_t>(CreateFileW(withDriveSeparator(path).c_str(), opening.access,
                                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                                  opening.flags | linkFlag, nullptr));
}

HANDLE handleOf(const FileHandle& file) {
    return reinterpret_cast<HANDLE>(file.native());
}

} // namespace

FileHandle::FileHandle(const std::filesystem::path& path, OpenFor purpose, Links links)
    : native_(open(path, openingFor(purpose), links)), error_(native_ == kNone ? GetLastError() : ERROR_SUCCESS) {}

FileHandle::~FileHandle() {
    if (*this) CloseHandle(handleOf(*this));
}

std::optional<uint64_t> FileHandle::size() const {
    LARGE_INTEGER size{};
    if (!*this || !GetFileSizeEx(handleOf(*this), &size)) return std::nullopt;
    return uint64_t(size.QuadPart);
}

std::optional<std::filesystem::path> FileHandle::finalPath() const {
    std::wstring text(32768, L'\0');
    const DWORD size =
        GetFinalPathNameByHandleW(handleOf(*this), text.data(), DWORD(text.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!size || size >= text.size()) return std::nullopt;
    text.resize(size);
    if (text.ends_with(L'\\')) text.pop_back();
    return text;
}

bool FileHandle::seek(uint64_t offset) const {
    return SetFilePointerEx(handleOf(*this), LARGE_INTEGER{.QuadPart = LONGLONG(offset)}, nullptr, FILE_BEGIN) != FALSE;
}

std::optional<size_t> FileHandle::read(void* buffer, size_t size) const {
    DWORD got = 0;
    if (!ReadFile(handleOf(*this), buffer, DWORD(size), &got, nullptr)) return std::nullopt;
    return got;
}

std::optional<size_t> FileHandle::readAt(uint64_t offset, void* buffer, size_t size) const {
    return seek(offset) ? read(buffer, size) : std::nullopt;
}

} // namespace camel::platform
