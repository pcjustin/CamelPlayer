// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Console.h"

#include <windows.h>
#include <conio.h>
#include <cstdlib>
#include <corecrt_startup.h>

#include "Common/platform/win/WideText.h"

namespace camel::platform {

void writeUtf8ToConsole() {
    SetConsoleOutputCP(CP_UTF8);
}

std::vector<std::string> programArguments() {
    std::vector<std::string> arguments;
    if (!__wargv && _configure_wide_argv(_crt_argv_unexpanded_arguments) != 0) return arguments;
    for (int i = 1; i < __argc; ++i) arguments.push_back(toUtf8(__wargv[i]));
    return arguments;
}

std::optional<int> pressedKey() {
    if (!_kbhit()) return std::nullopt;
    return _getch();
}

} // namespace camel::platform
