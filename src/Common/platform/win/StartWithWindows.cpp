// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/win/StartWithWindows.h"

#include <windows.h>

#include <array>

#include "Common/platform/win/WideText.h"
#include "Common/util/Log.h"

namespace camel::startup {

namespace {

std::wstring readString(const std::wstring& key, const std::wstring& name) {
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name.c_str(), RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
        bytes < sizeof(wchar_t))
        return {};
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name.c_str(), RRF_RT_REG_SZ, nullptr, value.data(), &bytes) != ERROR_SUCCESS)
        return {};
    value.resize(wcsnlen(value.c_str(), value.size()));
    return value;
}

std::wstring registeredCommand(const Keys& keys) {
    return readString(toWide(keys.run), toWide(keys.name));
}

std::wstring wideCommandFor(const std::filesystem::path& program) {
    return L"\"" + program.native() + L"\" " + toWide(kBackgroundArgument);
}

bool disabled(const Keys& keys) {
    std::array<BYTE, 12> startupApproval{};
    auto bytes = DWORD(startupApproval.size());
    if (RegGetValueW(HKEY_CURRENT_USER, toWide(keys.approved).c_str(), toWide(keys.name).c_str(), RRF_RT_REG_BINARY, nullptr,
                     startupApproval.data(), &bytes) != ERROR_SUCCESS ||
        bytes == 0)
        return false;
    const bool oddFirstByteMeansOff = (startupApproval[0] & 1) != 0;
    return oddFirstByteMeansOff;
}

} // namespace

std::string commandFor(const std::filesystem::path& program) {
    return toUtf8(wideCommandFor(program));
}

State state(const Keys& keys) {
    State s;
    s.command = toUtf8(registeredCommand(keys));
    s.registered = !s.command.empty();
    s.disabledInWindows = s.registered && disabled(keys);
    return s;
}

bool enable(const std::filesystem::path& program, const Keys& keys) {
    const std::wstring command = wideCommandFor(program);
    const LSTATUS status = RegSetKeyValueW(HKEY_CURRENT_USER, toWide(keys.run).c_str(), toWide(keys.name).c_str(), REG_SZ,
                                           command.c_str(), DWORD((command.size() + 1) * sizeof(wchar_t)));
    if (status == ERROR_SUCCESS) return true;
    log::warn("start with Windows: cannot add the Run entry (%ld)", static_cast<long>(status));
    return false;
}

bool disable(const Keys& keys) {
    const LSTATUS status = RegDeleteKeyValueW(HKEY_CURRENT_USER, toWide(keys.run).c_str(), toWide(keys.name).c_str());
    if (status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND) return true;
    log::warn("start with Windows: cannot remove the Run entry (%ld)", static_cast<long>(status));
    return false;
}

void follow(const std::filesystem::path& program, const Keys& keys) {
    const auto registered = registeredCommand(keys);
    if (!registered.empty() && registered != wideCommandFor(program)) enable(program, keys);
}

bool isBackgroundStart(std::string_view commandLine) {
    size_t at = 0;
    while (at < commandLine.size()) {
        while (at < commandLine.size() && (commandLine[at] == ' ' || commandLine[at] == '\t')) ++at;
        std::string argument;
        bool quoted = false;
        for (; at < commandLine.size() && (quoted || (commandLine[at] != ' ' && commandLine[at] != '\t')); ++at) {
            if (commandLine[at] == '"')
                quoted = !quoted;
            else
                argument += commandLine[at];
        }
        if (argument == kBackgroundArgument) return true;
    }
    return false;
}

Launch launchFor(bool background, bool running) {
    if (running) return background ? Launch::Nothing : Launch::ShowRunning;
    return background ? Launch::StartHidden : Launch::Start;
}

} // namespace camel::startup
