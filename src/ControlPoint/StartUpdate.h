// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <filesystem>
#include <string>

#include "Common/settings/Settings.h"

namespace ui {

void updateServerAtStart(const camel::ControlledServer& server, const std::string& token);
bool updateThisAtStart(const std::filesystem::path& data);
void confirmInstalledUpdate(const std::filesystem::path& data);

} // namespace ui
