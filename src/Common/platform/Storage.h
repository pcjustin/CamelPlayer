// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <filesystem>

namespace camel::platform {

// Whether the local drive holding `path` incurs a seek penalty, as a hard disk does and an SSD does not, by what the
// system reports for it. False for a network share and for a drive that cannot be asked.
bool hasSeekPenalty(const std::filesystem::path& path);

} // namespace camel::platform
