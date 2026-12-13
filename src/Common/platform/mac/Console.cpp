// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Console.h"

#include <crt_externs.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

namespace camel::platform {

void writeUtf8ToConsole() {}

std::vector<std::string> programArguments() {
    const int count = *_NSGetArgc();
    char** values = *_NSGetArgv();
    return {values + (count > 0 ? 1 : 0), values + count};
}

std::optional<int> pressedKey() {
    termios usual{};
    const bool terminal = tcgetattr(STDIN_FILENO, &usual) == 0;
    if (terminal) {
        termios keyByKey = usual;
        keyByKey.c_lflag &= ~tcflag_t(ICANON | ECHO);
        tcsetattr(STDIN_FILENO, TCSANOW, &keyByKey);
    }
    pollfd input{STDIN_FILENO, POLLIN, 0};
    unsigned char key = 0;
    const bool pressed = poll(&input, 1, 0) == 1 && (input.revents & POLLIN) && read(STDIN_FILENO, &key, 1) == 1;
    if (terminal) tcsetattr(STDIN_FILENO, TCSANOW, &usual);
    if (!pressed) return std::nullopt;
    return key;
}

} // namespace camel::platform
