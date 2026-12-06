// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Environment.h"

#include <windows.h>

#include "Common/platform/win/WideText.h"

namespace camel::platform {

namespace {

std::optional<std::wstring> environmentValue(const char* name) {
    const std::wstring wideName = toWide(name);
    const DWORD sizeWithTerminator = GetEnvironmentVariableW(wideName.c_str(), nullptr, 0);
    if (sizeWithTerminator == 0) return std::nullopt;
    std::wstring value(sizeWithTerminator, L'\0');
    value.resize(GetEnvironmentVariableW(wideName.c_str(), value.data(), DWORD(value.size())));
    return value;
}

} // namespace

std::optional<std::string> environmentText(const char* name) {
    const auto value = environmentValue(name);
    if (!value) return std::nullopt;
    return toUtf8(*value);
}

std::filesystem::path environmentPath(const char* name) {
    return environmentValue(name).value_or(std::wstring());
}

} // namespace camel::platform
