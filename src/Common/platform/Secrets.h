// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <string>

namespace camel::platform {

std::string sealedForThisUser(const std::string& plain, const std::string& description);
std::string openedForThisUser(const std::string& sealed);

} // namespace camel::platform
