// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Storage.h"

#include <windows.h>
#include <shlwapi.h>
#include <winioctl.h>
#include <winnetwk.h>
#include <wil/resource.h>

#include <algorithm>
#include <chrono>
#include <cwchar>
#include <iterator>
#include <utility>

#include "Common/platform/Paths.h"
#include "Common/platform/win/WideText.h"

#pragma comment(lib, "mpr.lib")
#pragma comment(lib, "shlwapi.lib")

namespace camel::platform {

namespace {

constexpr uint64_t kMultipleOfEverySectorSize = uint64_t{64} * 1024;
constexpr DWORD kReadAtOnce = 1024 * 1024;

std::wstring lowercasedForUser(std::wstring text) {
    CharLowerBuffW(text.data(), DWORD(text.size()));
    return text;
}

bool namesMappedDrive(const std::wstring& path) {
    return GetDriveTypeW(path.substr(0, 3).c_str()) == DRIVE_REMOTE;
}

std::optional<std::wstring> shareBehind(const std::wstring& drive) {
    std::wstring share(32768, L'\0');
    auto size = DWORD(share.size());
    if (WNetGetConnectionW(drive.c_str(), share.data(), &size) != NO_ERROR) return std::nullopt;
    share.resize(std::wcslen(share.data()));
    return share;
}

} // namespace

bool hasSeekPenalty(const std::filesystem::path& path) {
    std::wstring text = path.wstring();
    if (text.starts_with(L"\\\\?\\") && text.size() > 5 && text[5] == L':') text.erase(0, 4);
    const bool isShare = text.starts_with(L"\\\\") && !text.starts_with(L"\\\\?\\");
    if (isShare) return false;
    wchar_t mount[MAX_PATH]{}, volume[64]{};
    if (!GetVolumePathNameW(text.c_str(), mount, DWORD(std::size(mount))) || GetDriveTypeW(mount) != DRIVE_FIXED ||
        !GetVolumeNameForVolumeMountPointW(mount, volume, DWORD(std::size(volume))))
        return false;
    std::wstring device = volume;
    if (device.ends_with(L'\\')) device.pop_back();
    const HANDLE handle = CreateFileW(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceSeekPenaltyProperty;
    query.QueryType = PropertyStandardQuery;
    DEVICE_SEEK_PENALTY_DESCRIPTOR seek{};
    DWORD returned = 0;
    const bool asked = DeviceIoControl(handle, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &seek, sizeof(seek),
                                       &returned, nullptr) != 0;
    CloseHandle(handle);
    return asked && returned >= sizeof(seek) && seek.IncursSeekPenalty;
}

bool isOnNetwork(const std::filesystem::path& path) {
    const auto absolute = std::filesystem::absolute(path);
    if (_wcsnicmp(absolute.c_str(), LR"(\\?\UNC\)", 8) == 0 || PathIsNetworkPathW(absolute.c_str())) return true;
    const auto root = absolute.root_path();
    return !root.empty() && GetDriveTypeW(root.c_str()) == DRIVE_REMOTE;
}

bool isSpelledOnNetwork(const std::filesystem::path& path) {
    std::wstring text = path.native();
    if (text.starts_with(LR"(\\?\UNC\)") || text.starts_with(LR"(\\?\unc\)")) return true;
    if (text.starts_with(LR"(\\?\)")) text = text.substr(4);
    if (text.starts_with(LR"(\\)")) return true;
    return text.size() >= 3 && text[1] == L':' && namesMappedDrive(text);
}

std::filesystem::path networkServerOf(const std::filesystem::path& path) {
    std::wstring text = usualSpelling(path).native();
    if (text.size() > 2 && text[1] == L':' && namesMappedDrive(text)) {
        auto share = shareBehind(text.substr(0, 2));
        if (!share) return lowercasedForUser(text.substr(0, 2));
        text = std::move(*share);
    }
    if (!text.starts_with(LR"(\\)")) return {};
    return lowercasedForUser(text.substr(0, text.find(L'\\', 2)));
}

std::string storageIdentity(const std::filesystem::path& path) {
    std::wstring text = path.native();
    if (text.starts_with(LR"(\\?\)") && text.size() > 5 && text[5] == L':') text.erase(0, 4);
    if (text.size() > 2 && text[1] == L':' && namesMappedDrive(text)) {
        const auto share = shareBehind(text.substr(0, 2));
        if (!share) return {};
        text = *share + text.substr(2);
    }
    if (_wcsnicmp(text.c_str(), LR"(\\?\UNC\)", 8) == 0) text = LR"(\\)" + text.substr(8);
    if (text.starts_with(LR"(\\)") && !text.starts_with(LR"(\\?\)")) {
        const auto server = text.find(L'\\', 2);
        if (server == std::wstring::npos) return {};
        const auto end = text.find(L'\\', server + 1);
        if (end != std::wstring::npos) text.resize(end);
    } else {
        wchar_t mount[32768]{}, guid[64]{};
        if (!GetVolumePathNameW(text.c_str(), mount, DWORD(std::size(mount))) ||
            !GetVolumeNameForVolumeMountPointW(mount, guid, DWORD(std::size(guid))))
            return {};
        text = guid;
    }
    return toUtf8(lowercasedForUser(text));
}

std::string volumeLabel(const std::filesystem::path& root) {
    wchar_t label[MAX_PATH + 1]{};
    if (!GetVolumeInformationW(root.c_str(), label, DWORD(std::size(label)), nullptr, nullptr, nullptr, nullptr, 0)) return {};
    return toUtf8(label);
}

void dropFromCache(const std::filesystem::path& file) {
    // Windows drops a file's cached pages when it is opened unbuffered.
    const wil::unique_hfile opened(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                               nullptr, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, nullptr));
}

std::optional<double> uncachedBytesPerSecond(const std::filesystem::path& file, uint64_t offset, uint64_t bytes) {
    const wil::unique_hfile opened(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                               nullptr, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN,
                                               nullptr));
    if (!opened) return std::nullopt;
    const wil::unique_virtualalloc_ptr<> buffer(VirtualAlloc(nullptr, kReadAtOnce, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!buffer) return std::nullopt;
    LARGE_INTEGER at{};
    at.QuadPart = LONGLONG(offset / kMultipleOfEverySectorSize * kMultipleOfEverySectorSize);
    uint64_t read = 0;
    const auto start = std::chrono::steady_clock::now();
    if (SetFilePointerEx(opened.get(), at, nullptr, FILE_BEGIN)) {
        while (read < bytes) {
            DWORD got = 0;
            if (!ReadFile(opened.get(), buffer.get(), kReadAtOnce, &got, nullptr) || !got) break;
            read += got;
        }
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (read < std::min<uint64_t>(bytes, kReadAtOnce) || seconds <= 0) return std::nullopt;
    return double(read) / seconds;
}

} // namespace camel::platform
