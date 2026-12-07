// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace camel::platform {

struct BrowsableFolder {
    std::string name;
    std::filesystem::path path;
};

std::vector<BrowsableFolder> drives();
bool namesComputer(const std::filesystem::path& path);
std::vector<BrowsableFolder> sharesOf(const std::filesystem::path& computer);
std::vector<BrowsableFolder> shownFoldersIn(const std::filesystem::path& folder);
bool isBeforeInNameOrder(const std::string& a, const std::string& b);

} // namespace camel::platform
