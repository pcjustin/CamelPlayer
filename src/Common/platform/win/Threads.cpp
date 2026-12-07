// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Threads.h"

#include <windows.h>

namespace camel::platform {

uint32_t threadId() {
    return GetCurrentThreadId();
}

} // namespace camel::platform
