// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <vector>

#include "Common/platform/Sockets.h"

namespace camel::platform {

std::vector<Ipv4> adapterAddresses(unsigned long firstGuessOfBytes);

} // namespace camel::platform
