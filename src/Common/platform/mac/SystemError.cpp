// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/SystemError.h"

#include <cerrno>
#include <cstring>

namespace camel::platform {

bool meansMissing(SystemError error) {
    return error == ENOENT || error == ENOTDIR;
}

bool meansAccessDenied(SystemError error) {
    return error == EACCES || error == EPERM;
}

bool meansHeldByAnother(SystemError error) {
    return error == EBUSY || error == ETXTBSY;
}

std::string systemMessage(SystemError error) {
    char text[256] = {};
    if (strerror_r(int(error), text, sizeof text) != 0 || !text[0]) return "error " + std::to_string(error);
    return text;
}

} // namespace camel::platform
