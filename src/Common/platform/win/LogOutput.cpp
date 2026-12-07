// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/LogOutput.h"

#include <windows.h>
#include <share.h>

namespace camel::platform {

void writeToDebugger(const char* line) {
    OutputDebugStringA(line);
}

std::FILE* openToAppendWhileOthersRead(const std::filesystem::path& file) {
    return _wfsopen(file.c_str(), L"a", _SH_DENYNO);
}

} // namespace camel::platform
