// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <string>

namespace camel::platform {

using SystemError = uint32_t;

bool meansMissing(SystemError error);
bool meansAccessDenied(SystemError error);
bool meansHeldByAnother(SystemError error);
std::string systemMessage(SystemError error);

} // namespace camel::platform
