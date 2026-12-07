// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/FileIdentity.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <iterator>
#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "Common/platform/Storage.h"
#include "Common/platform/win/Reparse.h"
#include "Common/platform/win/WideText.h"

namespace camel::platform {

namespace {

std::string localVolumeKey(DWORD serial, const std::filesystem::path& path) {
    static std::mutex mutex;
    static std::map<std::pair<DWORD, std::wstring>, std::string> keys;
    std::wstring drive = path.root_path().wstring();
    std::ranges::transform(drive, drive.begin(), [](wchar_t c) { return wchar_t(towlower(c)); });
    const auto volume = std::pair(serial, drive);
    {
        std::scoped_lock lock(mutex);
        if (const auto found = keys.find(volume); found != keys.end()) return found->second;
    }
    std::string key;
    wchar_t mount[32768]{}, guid[64]{}, filesystem[32]{};
    if (GetVolumePathNameW(path.c_str(), mount, DWORD(std::size(mount))) &&
        GetVolumeNameForVolumeMountPointW(mount, guid, DWORD(std::size(guid))) &&
        GetVolumeInformationW(mount, nullptr, 0, nullptr, nullptr, nullptr, filesystem, DWORD(std::size(filesystem)))) {
        if (_wcsicmp(filesystem, L"NTFS") == 0 || _wcsicmp(filesystem, L"ReFS") == 0) key = toUtf8(guid);
        std::scoped_lock lock(mutex);
        keys.emplace(volume, key);
    }
    return key;
}

int64_t ticks(const FILETIME& time) {
    return int64_t((uint64_t(time.dwHighDateTime) << 32) | time.dwLowDateTime);
}

} // namespace

FileVersion versionOf(const FileHandle& file, const std::filesystem::path& path) {
    const auto handle = reinterpret_cast<HANDLE>(file.native());
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info)) throw std::runtime_error("cannot read file identity");
    if (openedLink(handle, info.dwFileAttributes)) throw std::runtime_error("a link is not a file identity");
    const uint64_t index = (uint64_t(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
    FileVersion out;
    out.size = int64_t((uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow);
    out.mtime = ticks(info.ftLastWriteTime);
    out.volume = info.dwVolumeSerialNumber;
    out.created = ticks(info.ftCreationTime);
    out.legacyIndex.resize(sizeof(index));
    memcpy(out.legacyIndex.data(), &index, sizeof(index));
    out.index = out.legacyIndex;
    FILE_ID_INFO id{};
    if (GetFileInformationByHandleEx(handle, FileIdInfo, &id, sizeof(id))) {
        out.index.assign(std::begin(id.FileId.Identifier), std::end(id.FileId.Identifier));
        if (!isOnNetwork(path)) out.volumeKey = localVolumeKey(info.dwVolumeSerialNumber, path);
    }
    return out;
}

bool isFolderItself(const FileHandle& file) {
    const auto handle = reinterpret_cast<HANDLE>(file.native());
    BY_HANDLE_FILE_INFORMATION info{};
    return GetFileInformationByHandle(handle, &info) && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
           !openedLink(handle, info.dwFileAttributes);
}

} // namespace camel::platform
