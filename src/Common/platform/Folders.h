// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <filesystem>

namespace camel {

std::filesystem::path defaultDataFolder();
std::filesystem::path defaultDataFolderWithItsParentMade();
std::filesystem::path chosenDataFolder();
bool chooseDataFolder(const std::filesystem::path& folder);
bool sameFolder(const std::filesystem::path& a, const std::filesystem::path& b);

namespace platform {

std::filesystem::path temporaryFolder();
bool mayWriteIn(const std::filesystem::path& folder);
bool onlyAdministratorMayWriteIn(const std::filesystem::path& folder);

} // namespace platform

} // namespace camel
