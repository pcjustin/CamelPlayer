// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The data folder the user moved the data to (Settings › Reset and data), kept in the registry under the current user
// so that every start finds it, Start with Windows, an update's restart and a new version unzipped elsewhere included.
// Header-only: CamelUpdater.exe reads it too.
#pragma once

#include <windows.h>
#include <shlobj.h>

#include <filesystem>
#include <string>

namespace camel {

// CAMELPLAYER_KEY names another key for test runs, which must leave the user's own choice alone.
inline std::wstring dataFolderKey() {
    std::wstring key(GetEnvironmentVariableW(L"CAMELPLAYER_KEY", nullptr, 0), L'\0');
    if (!key.empty()) key.resize(GetEnvironmentVariableW(L"CAMELPLAYER_KEY", key.data(), DWORD(key.size())));
    return key.empty() ? L"Software\\CamelPlayer" : key;
}

// %LOCALAPPDATA%\CamelPlayer, whether or not it exists.
inline std::filesystem::path defaultDataFolder() {
    PWSTR base = nullptr;
    std::filesystem::path folder;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base)))
        folder = std::filesystem::path(base) / L"CamelPlayer";
    CoTaskMemFree(base);
    return folder;
}

// Spelled alike, whatever the case and a closing backslash: what Windows takes for one folder.
inline bool sameFolder(const std::filesystem::path& a, const std::filesystem::path& b) {
    auto x = a.lexically_normal().wstring(), y = b.lexically_normal().wstring();
    while (x.size() > 3 && (x.ends_with(L'\\') || x.ends_with(L'/'))) x.pop_back();
    while (y.size() > 3 && (y.ends_with(L'\\') || y.ends_with(L'/'))) y.pop_back();
    return CompareStringOrdinal(x.c_str(), int(x.size()), y.c_str(), int(y.size()), TRUE) == CSTR_EQUAL;
}

// Empty while the data is in the default folder.
inline std::filesystem::path chosenDataFolder() {
    const auto key = dataFolderKey();
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), L"DataFolder", RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
        bytes < sizeof(wchar_t))
        return {};
    std::wstring folder(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), L"DataFolder", RRF_RT_REG_SZ, nullptr, folder.data(), &bytes) !=
        ERROR_SUCCESS)
        return {};
    folder.resize(wcsnlen(folder.c_str(), folder.size()));
    return folder;
}

// The default folder is kept as no choice at all. False when the registry could not be written.
inline bool chooseDataFolder(const std::filesystem::path& folder) {
    const auto key = dataFolderKey();
    if (folder.empty() || sameFolder(folder, defaultDataFolder())) {
        const LSTATUS removed = RegDeleteKeyValueW(HKEY_CURRENT_USER, key.c_str(), L"DataFolder");
        return removed == ERROR_SUCCESS || removed == ERROR_FILE_NOT_FOUND;
    }
    const std::wstring text = folder.wstring();
    return RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), L"DataFolder", REG_SZ, text.c_str(),
                           DWORD((text.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

} // namespace camel
