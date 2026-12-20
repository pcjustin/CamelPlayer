// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Text files older than Unicode, read alike on every platform whatever its language.
#pragma once
#include <string>
#include <string_view>

namespace camel::server {

// `bytes` in UTF-8, taken for the one of Big5, GBK, Shift-JIS, Korean and Latin-1 they look most like. What is too short to
// tell is Big5, or Latin-1 where it is no Big5;
// a line that cannot be read is left empty.
std::string utf8FromLegacy(std::string_view bytes);

// A text file's bytes in UTF-8 or UTF-16 of either order with a byte order mark, else UTF-8, else as utf8FromLegacy.
std::string utf8FromText(std::string bytes);

} // namespace camel::server
