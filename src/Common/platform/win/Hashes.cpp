// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Hashes.h"

#include <windows.h>
#include <bcrypt.h>

#include <stdexcept>
#include <string>

#pragma comment(lib, "bcrypt.lib")

namespace camel::platform {

namespace {

PUCHAR onlyRead(std::string_view data) {
    return reinterpret_cast<PUCHAR>(const_cast<char*>(data.data()));
}

template <size_t Bytes>
std::array<uint8_t, Bytes> hashOf(BCRYPT_ALG_HANDLE algorithm, const char* name, std::string_view key, std::string_view data) {
    std::array<uint8_t, Bytes> digest{};
    if (BCryptHash(algorithm, onlyRead(key), ULONG(key.size()), onlyRead(data), ULONG(data.size()), digest.data(),
                   ULONG(Bytes)) != 0)
        throw std::runtime_error(std::string(name) + " is not available");
    return digest;
}

} // namespace

std::array<uint8_t, 20> sha1Of(std::string_view data) {
    return hashOf<20>(BCRYPT_SHA1_ALG_HANDLE, "SHA-1", {}, data);
}

std::array<uint8_t, 32> sha256Of(std::string_view data) {
    return hashOf<32>(BCRYPT_SHA256_ALG_HANDLE, "SHA-256", {}, data);
}

std::array<uint8_t, 32> hmacSha256Of(std::string_view key, std::string_view data) {
    return hashOf<32>(BCRYPT_HMAC_SHA256_ALG_HANDLE, "HMAC-SHA-256", key, data);
}

std::array<uint8_t, 64> sha512Of(std::string_view data) {
    return hashOf<64>(BCRYPT_SHA512_ALG_HANDLE, "SHA-512", {}, data);
}

std::array<uint8_t, 64> hmacSha512Of(std::string_view key, std::string_view data) {
    return hashOf<64>(BCRYPT_HMAC_SHA512_ALG_HANDLE, "HMAC-SHA-512", key, data);
}

} // namespace camel::platform
