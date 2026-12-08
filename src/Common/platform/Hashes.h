// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace camel::platform {

std::array<uint8_t, 20> sha1Of(std::string_view data);
std::array<uint8_t, 32> sha256Of(std::string_view data);
std::array<uint8_t, 32> hmacSha256Of(std::string_view key, std::string_view data);
std::array<uint8_t, 64> sha512Of(std::string_view data);
std::array<uint8_t, 64> hmacSha512Of(std::string_view key, std::string_view data);

} // namespace camel::platform
