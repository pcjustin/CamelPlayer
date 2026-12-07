// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/SystemInfo.h"

#include <windows.h>

#include <array>
#include <iterator>

#include "Common/platform/win/WideText.h"

namespace camel::platform {

namespace {

constexpr wchar_t kVersionKey[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
constexpr unsigned long kFirstBuildOfWindows11 = 22000;

std::string versionText(const wchar_t* name) {
    std::array<wchar_t, 256> value{};
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, kVersionKey, name, RRF_RT_REG_SZ, nullptr, value.data(), &size) != ERROR_SUCCESS)
        return {};
    return toUtf8(value.data());
}

DWORD versionNumber(const wchar_t* name) {
    DWORD value = 0;
    DWORD size = sizeof(value);
    RegGetValueW(HKEY_LOCAL_MACHINE, kVersionKey, name, RRF_RT_REG_DWORD, nullptr, &value, &size);
    return value;
}

} // namespace

std::string systemDescription() {
    const auto build = versionText(L"CurrentBuildNumber");
    const char* generation = !build.empty() && std::stoul(build) >= kFirstBuildOfWindows11 ? "11" : "10";
    return std::string("Windows ") + generation + " " + versionText(L"DisplayVersion") + ", build " + build + "." +
           std::to_string(versionNumber(L"UBR")) + " (" + versionText(L"EditionID") + ")";
}

std::string computerName() {
    wchar_t name[MAX_COMPUTERNAME_LENGTH + 1] = {};
    auto size = DWORD(std::size(name));
    if (!GetComputerNameW(name, &size)) return {};
    return toUtf8(std::wstring_view(name, size));
}

} // namespace camel::platform
