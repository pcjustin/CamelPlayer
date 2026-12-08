// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/RandomBytes.h"

#include <windows.h>
#include <bcrypt.h>

#include <stdexcept>

namespace camel::platform {

void fillWithRandomBytes(void* data, size_t size) {
    if (BCryptGenRandom(nullptr, static_cast<PUCHAR>(data), ULONG(size), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        throw std::runtime_error("no random numbers");
}

} // namespace camel::platform
