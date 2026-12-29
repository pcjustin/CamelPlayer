// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Files.h"

#include <windows.h>
#include <wil/resource.h>
#include <share.h>

#include <algorithm>
#include <array>

#include "Common/platform/win/WideText.h"

namespace camel::platform {

namespace {

constexpr uint64_t kFileTimeUnitsPerSecond = 10'000'000;
constexpr int64_t kSecondsFrom1601To1970 = 11'644'473'600;

std::optional<SystemError> move(const std::filesystem::path& from, const std::filesystem::path& to, DWORD flags) {
    if (MoveFileExW(from.c_str(), to.c_str(), flags)) return std::nullopt;
    return GetLastError();
}

DWORD CALLBACK tellProgress(LARGE_INTEGER, LARGE_INTEGER copied, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD, HANDLE, HANDLE,
                            LPVOID progress) {
    const auto& tell = *static_cast<const std::function<void(uint64_t)>*>(progress);
    if (tell) tell(uint64_t(copied.QuadPart));
    return PROGRESS_CONTINUE;
}

} // namespace

PathState stateOf(const std::filesystem::path& path) {
    const DWORD attributes = GetFileAttributesW(withDriveSeparator(path).c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return {false, false, GetLastError()};
    return {true, (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0, ERROR_SUCCESS};
}

SizeAndTime sizeAndTimeOf(const std::filesystem::path& file) {
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &attributes)) return {0, 0, GetLastError()};
    const auto written = (uint64_t(attributes.ftLastWriteTime.dwHighDateTime) << 32) | attributes.ftLastWriteTime.dwLowDateTime;
    return {(uint64_t(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow,
            int64_t(written / kFileTimeUnitsPerSecond) - kSecondsFrom1601To1970, ERROR_SUCCESS};
}

std::optional<SystemError> flushToDisk(const std::filesystem::path& file) {
    const wil::unique_hfile written(
        CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!written) return GetLastError();
    if (!FlushFileBuffers(written.get())) return ERROR_WRITE_FAULT;
    return std::nullopt;
}

std::optional<SystemError> replaceFile(const std::filesystem::path& from, const std::filesystem::path& to) {
    return move(from, to, MOVEFILE_REPLACE_EXISTING);
}

std::optional<SystemError> replaceFileOnDisk(const std::filesystem::path& from, const std::filesystem::path& to) {
    return move(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

std::optional<SystemError> moveToFreeName(const std::filesystem::path& from, const std::filesystem::path& to) {
    return move(from, to, 0);
}

std::optional<SystemError> copyToNewFile(const std::filesystem::path& from, const std::filesystem::path& to,
                                         const std::function<void(uint64_t bytesCopied)>& progress) {
    void* tell = const_cast<std::function<void(uint64_t)>*>(&progress);
    if (CopyFileExW(from.c_str(), to.c_str(), tellProgress, tell, nullptr, COPY_FILE_FAIL_IF_EXISTS)) return std::nullopt;
    return GetLastError();
}

std::FILE* openToRead(const std::filesystem::path& file) {
    std::FILE* opened = nullptr;
    return _wfopen_s(&opened, longPath(file).c_str(), L"rb") == 0 ? opened : nullptr;
}

std::FILE* openToWriteAnew(const std::filesystem::path& file) {
    std::FILE* opened = nullptr;
    return _wfopen_s(&opened, file.c_str(), L"w+b") == 0 ? opened : nullptr;
}

std::FILE* openToWriteAnewWhileOthersRead(const std::filesystem::path& file) {
    return _wfsopen(file.c_str(), L"wb", _SH_DENYWR);
}

bool seekIn(std::FILE* file, int64_t offset, int origin) {
    return _fseeki64(file, offset, origin) == 0;
}

int64_t positionIn(std::FILE* file) {
    return _ftelli64(file);
}

void readPiecesAtOnce(const std::filesystem::path& file, std::span<FilePiece> pieces) {
    const wil::unique_hfile opened(CreateFileW(longPath(file).c_str(), GENERIC_READ,
                                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr));
    if (!opened) return;
    constexpr size_t kInFlight = 64;
    std::array<OVERLAPPED, kInFlight> reads{};
    std::array<wil::unique_event, kInFlight> done;
    for (auto& event : done) event.create(wil::EventOptions::ManualReset);
    for (size_t first = 0; first < pieces.size(); first += kInFlight) {
        const auto together = pieces.subspan(first, std::min(kInFlight, pieces.size() - first));
        std::array<bool, kInFlight> pending{};
        for (size_t i = 0; i < together.size(); i++) {
            reads[i] = {};
            reads[i].Offset = DWORD(together[i].offset);
            reads[i].OffsetHigh = DWORD(together[i].offset >> 32);
            reads[i].hEvent = done[i].get();
            pending[i] = ReadFile(opened.get(), together[i].bytes.data(), DWORD(together[i].bytes.size()), nullptr, &reads[i]) ||
                         GetLastError() == ERROR_IO_PENDING;
        }
        for (size_t i = 0; i < together.size(); i++) {
            DWORD got = 0;
            together[i].readWhole =
                pending[i] && GetOverlappedResult(opened.get(), &reads[i], &got, TRUE) && got == together[i].bytes.size();
        }
    }
}

} // namespace camel::platform
