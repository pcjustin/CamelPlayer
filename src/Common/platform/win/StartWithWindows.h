// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace camel::startup {

inline constexpr char kBackgroundArgument[] = "--background";

struct Keys {
    std::string run = "Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    std::string approved = "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
    std::string name = "CamelPlayer";
};

struct State {
    bool registered = false;
    bool disabledInWindows = false;
    std::string command;
    bool on() const { return registered && !disabledInWindows; }
};

std::string commandFor(const std::filesystem::path& program);
State state(const Keys& keys = {});
bool enable(const std::filesystem::path& program, const Keys& keys = {});
bool disable(const Keys& keys = {});
void follow(const std::filesystem::path& program, const Keys& keys = {});

bool isBackgroundStart(std::string_view commandLine);

enum class Launch { Start, StartHidden, ShowRunning, Nothing };
Launch launchFor(bool background, bool running);

} // namespace camel::startup
