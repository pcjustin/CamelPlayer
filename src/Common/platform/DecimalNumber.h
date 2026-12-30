// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <charconv>

namespace camel::platform {

std::from_chars_result decimalFromChars(const char* first, const char* last, double& value);

} // namespace camel::platform
