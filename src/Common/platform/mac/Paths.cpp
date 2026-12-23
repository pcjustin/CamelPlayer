// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Paths.h"

#include "Common/platform/TextFolding.h"

namespace camel {

std::filesystem::path pathFromUtf8(std::string_view text) {
    return std::string(text);
}

std::string utf8Of(const std::filesystem::path& path) {
    return path.native();
}

namespace platform {

std::filesystem::path pathOfAnyLength(const std::filesystem::path& path) {
    return path;
}

std::filesystem::path extendedSpelling(const std::filesystem::path& path) {
    return path;
}

std::filesystem::path usualSpelling(const std::filesystem::path& path) {
    return path;
}

std::filesystem::path spellingOnDisk(const std::filesystem::path& path) {
    auto spelled = path.root_path();
    for (const auto& part : path.relative_path()) {
        auto name = part;
        std::error_code error;
        for (const auto& entry : std::filesystem::directory_iterator(spelled, error)) {
            const auto listed = entry.path().filename();
            if (listed == part) {
                name = part;
                break;
            }
            if (lowercasedPath(listed) == lowercasedPath(part)) name = listed;
        }
        spelled /= name;
    }
    return spelled;
}

} // namespace platform

} // namespace camel
