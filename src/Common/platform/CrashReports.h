// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <chrono>
#include <filesystem>

namespace camel::platform {

void writeCrashReportsTo(const std::filesystem::path& folder, std::chrono::milliseconds fatalReportLimit);
std::filesystem::path crashReportFolder();
void writeFatalReportOnce(const char* suffix);
void writeReportOfRunningProcess(const char* suffix);

} // namespace camel::platform
