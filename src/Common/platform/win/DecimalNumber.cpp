// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/DecimalNumber.h"

namespace camel::platform {

std::from_chars_result decimalFromChars(const char* first, const char* last, double& value) {
    return std::from_chars(first, last, value);
}

} // namespace camel::platform
