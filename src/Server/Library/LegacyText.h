// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#include <string>
#include <string_view>

namespace camel::server {

std::string utf8FromLegacy(std::string_view bytes);

std::string utf8FromText(std::string bytes);

} // namespace camel::server
