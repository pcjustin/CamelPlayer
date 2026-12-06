// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace camel::platform {

std::optional<std::string> environmentText(const char* name);
std::filesystem::path environmentPath(const char* name);

} // namespace camel::platform
