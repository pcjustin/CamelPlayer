// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <filesystem>

namespace camel::platform {

std::filesystem::path programPath();
uint32_t processId();
double millisecondsSinceProcessStart();

struct ProcessMemory {
    uint64_t privateBytes = 0;
    uint64_t workingSet = 0;
    uint64_t peakWorkingSet = 0;
};
ProcessMemory processMemory();

} // namespace camel::platform
