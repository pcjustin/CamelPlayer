// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/LogOutput.h"

#include <os/log.h>

namespace camel::platform {

void writeToDebugger(const char* line) {
    os_log(OS_LOG_DEFAULT, "%{public}s", line);
}

std::FILE* openToAppendWhileOthersRead(const std::filesystem::path& file) {
    return std::fopen(file.c_str(), "a");
}

} // namespace camel::platform
