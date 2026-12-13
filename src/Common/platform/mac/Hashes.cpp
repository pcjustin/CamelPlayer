// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Hashes.h"

#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>

namespace camel::platform {

std::array<uint8_t, 20> sha1Of(std::string_view data) {
    std::array<uint8_t, 20> digest{};
    CC_SHA1(data.data(), CC_LONG(data.size()), digest.data());
    return digest;
}

std::array<uint8_t, 32> sha256Of(std::string_view data) {
    std::array<uint8_t, 32> digest{};
    CC_SHA256(data.data(), CC_LONG(data.size()), digest.data());
    return digest;
}

std::array<uint8_t, 32> hmacSha256Of(std::string_view key, std::string_view data) {
    std::array<uint8_t, 32> digest{};
    CCHmac(kCCHmacAlgSHA256, key.data(), key.size(), data.data(), data.size(), digest.data());
    return digest;
}

std::array<uint8_t, 64> sha512Of(std::string_view data) {
    std::array<uint8_t, 64> digest{};
    CC_SHA512(data.data(), CC_LONG(data.size()), digest.data());
    return digest;
}

std::array<uint8_t, 64> hmacSha512Of(std::string_view key, std::string_view data) {
    std::array<uint8_t, 64> digest{};
    CCHmac(kCCHmacAlgSHA512, key.data(), key.size(), data.data(), data.size(), digest.data());
    return digest;
}

} // namespace camel::platform
