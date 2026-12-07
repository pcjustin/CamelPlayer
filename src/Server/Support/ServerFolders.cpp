// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Support/ServerFolders.h"

#include <algorithm>

#include "Common/platform/BrowsableFolders.h"
#include "Common/platform/Paths.h"

namespace camel::server {

std::vector<ServerFolder> foldersIn(const std::string& pathUtf8) {
    const auto path = pathFromUtf8(pathUtf8);
    auto found = path.empty()                    ? platform::drives()
                 : platform::namesComputer(path) ? platform::sharesOf(path)
                                                 : platform::shownFoldersIn(path);
    if (!path.empty()) std::ranges::sort(found, platform::isBeforeInNameOrder, &platform::BrowsableFolder::name);
    std::vector<ServerFolder> out;
    out.reserve(found.size());
    for (const auto& folder : found) out.push_back({folder.name, utf8Of(folder.path)});
    return out;
}

} // namespace camel::server
