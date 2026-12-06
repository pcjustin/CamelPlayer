// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Paths.h"

#include "Common/platform/win/WideText.h"

namespace camel {

std::filesystem::path pathFromUtf8(std::string_view text) {
    return toWide(text);
}

std::string utf8Of(const std::filesystem::path& path) {
    return toUtf8(path.native());
}

} // namespace camel
