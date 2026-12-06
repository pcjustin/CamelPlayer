// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Storage.h"

#include <windows.h>
#include <winioctl.h>

#include <iterator>
#include <string>

namespace camel::platform {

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

} // namespace camel::platform
