// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/BrowsableFolders.h"

#include <windows.h>
#include <lm.h>
#include <shlwapi.h>

#include <cwchar>
#include <stdexcept>
#include <string_view>

#include "Common/platform/Storage.h"
#include "Common/platform/win/WideText.h"

#pragma comment(lib, "netapi32.lib")
#pragma comment(lib, "shlwapi.lib")

namespace camel::platform {

std::vector<BrowsableFolder> drives() {
    std::vector<BrowsableFolder> out;
    std::wstring letters(512, L'\0');
    letters.resize(GetLogicalDriveStringsW(DWORD(letters.size()), letters.data()));
    for (const wchar_t* root = letters.c_str(); *root; root += wcslen(root) + 1) {
        const UINT type = GetDriveTypeW(root);
        if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_REMOTE) continue;
        std::string name = toUtf8(std::wstring_view(root, 2));
        const bool computerMayBeAsleep = type == DRIVE_REMOTE;
        if (auto label = computerMayBeAsleep ? std::string() : volumeLabel(root); !label.empty())
            name = label.append(" (").append(name).append(")");
        out.push_back({name, root});
    }
    return out;
}

bool namesComputer(const std::filesystem::path& path) {
    const auto& text = path.native();
    return text.size() > 2 && text.starts_with(LR"(\\)") && text.find_first_of(LR"(\/)", 2) == std::wstring::npos;
}

std::vector<BrowsableFolder> sharesOf(const std::filesystem::path& computer) {
    SHARE_INFO_1* info = nullptr;
    DWORD read = 0, total = 0;
    const NET_API_STATUS status = NetShareEnum(const_cast<wchar_t*>(computer.c_str()), 1, reinterpret_cast<BYTE**>(&info),
                                               MAX_PREFERRED_LENGTH, &read, &total, nullptr);
    if (status != NERR_Success && status != ERROR_MORE_DATA)
        throw std::runtime_error("the shares of " + toUtf8(computer.native()) + " cannot be listed (" + std::to_string(status) +
                                 ")");
    std::vector<BrowsableFolder> out;
    for (DWORD i = 0; i < read; ++i) {
        const std::wstring name = info[i].shi1_netname;
        if ((info[i].shi1_type & STYPE_MASK) != STYPE_DISKTREE || (info[i].shi1_type & STYPE_SPECIAL) || name.ends_with(L'$'))
            continue;
        out.push_back({toUtf8(name), std::wstring(computer.native()).append(1, L'\\').append(name)});
    }
    NetApiBufferFree(info);
    return out;
}

std::vector<BrowsableFolder> shownFoldersIn(const std::filesystem::path& folder) {
    std::wstring path = folder.native();
    if (!path.ends_with(L'\\') && !path.ends_with(L'/')) path += L'\\';
    const std::wstring everything = path + L"*";
    WIN32_FIND_DATAW found{};
    const HANDLE find = FindFirstFileExW(everything.c_str(), FindExInfoBasic, &found, FindExSearchLimitToDirectories, nullptr,
                                         FIND_FIRST_EX_LARGE_FETCH);
    if (find == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        throw std::runtime_error(toUtf8(path) + " cannot be listed (" + std::to_string(error) + ")");
    }
    std::vector<BrowsableFolder> out;
    do {
        const std::wstring name = found.cFileName;
        if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || name == L"." || name == L"..") continue;
        if (found.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;
        out.push_back({toUtf8(name), path + name});
    } while (FindNextFileW(find, &found));
    FindClose(find);
    return out;
}

bool isBeforeInNameOrder(const std::string& a, const std::string& b) {
    return StrCmpLogicalW(toWide(a).c_str(), toWide(b).c_str()) < 0;
}

} // namespace camel::platform
