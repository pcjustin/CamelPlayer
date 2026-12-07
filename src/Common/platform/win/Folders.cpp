// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Folders.h"

#include <windows.h>
#include <shlobj.h>

#include <iterator>
#include <string>

#pragma comment(lib, "shell32.lib")

namespace camel {

namespace {

constexpr wchar_t kFolderValue[] = L"DataFolder";

std::wstring dataFolderKey() {
    std::wstring key(GetEnvironmentVariableW(L"CAMELPLAYER_KEY", nullptr, 0), L'\0');
    if (!key.empty()) key.resize(GetEnvironmentVariableW(L"CAMELPLAYER_KEY", key.data(), DWORD(key.size())));
    return key.empty() ? L"Software\\CamelPlayer" : key;
}

std::filesystem::path folderInLocalAppData(DWORD flags) {
    PWSTR base = nullptr;
    std::filesystem::path folder;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, flags, nullptr, &base)))
        folder = std::filesystem::path(base) / L"CamelPlayer";
    CoTaskMemFree(base);
    return folder;
}

std::wstring withoutClosingSeparators(const std::filesystem::path& folder) {
    auto text = folder.lexically_normal().wstring();
    while (text.size() > 3 && (text.ends_with(L'\\') || text.ends_with(L'/'))) text.pop_back();
    return text;
}

} // namespace

std::filesystem::path defaultDataFolder() {
    return folderInLocalAppData(0);
}

std::filesystem::path defaultDataFolderWithItsParentMade() {
    return folderInLocalAppData(KF_FLAG_CREATE);
}

bool sameFolder(const std::filesystem::path& a, const std::filesystem::path& b) {
    const auto x = withoutClosingSeparators(a), y = withoutClosingSeparators(b);
    return CompareStringOrdinal(x.c_str(), int(x.size()), y.c_str(), int(y.size()), TRUE) == CSTR_EQUAL;
}

std::filesystem::path chosenDataFolder() {
    const auto key = dataFolderKey();
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), kFolderValue, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
        bytes < sizeof(wchar_t))
        return {};
    std::wstring folder(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), kFolderValue, RRF_RT_REG_SZ, nullptr, folder.data(), &bytes) !=
        ERROR_SUCCESS)
        return {};
    folder.resize(wcsnlen(folder.c_str(), folder.size()));
    return folder;
}

bool chooseDataFolder(const std::filesystem::path& folder) {
    const auto key = dataFolderKey();
    if (folder.empty() || sameFolder(folder, defaultDataFolder())) {
        const LSTATUS removed = RegDeleteKeyValueW(HKEY_CURRENT_USER, key.c_str(), kFolderValue);
        return removed == ERROR_SUCCESS || removed == ERROR_FILE_NOT_FOUND;
    }
    const std::wstring text = folder.wstring();
    return RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), kFolderValue, REG_SZ, text.c_str(),
                           DWORD((text.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

namespace platform {

std::filesystem::path temporaryFolder() {
    wchar_t folder[MAX_PATH + 1] = {};
    if (!GetTempPathW(DWORD(std::size(folder)), folder)) return {};
    return folder;
}

bool mayWriteIn(const std::filesystem::path& folder) {
    const auto probe = folder / L"camelplayer-write-check";
    const HANDLE file = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    CloseHandle(file);
    return true;
}

bool onlyAdministratorMayWriteIn(const std::filesystem::path& folder) {
    const auto probe = folder / L"camelplayer-update-check";
    const HANDLE file = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (file == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_ACCESS_DENIED;
    CloseHandle(file);
    return false;
}

} // namespace platform

} // namespace camel
