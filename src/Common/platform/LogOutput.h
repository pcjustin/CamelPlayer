// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdio>
#include <filesystem>

namespace camel::platform {

void writeToDebugger(const char* line);
std::FILE* openToAppendWhileOthersRead(const std::filesystem::path& file);

} // namespace camel::platform
