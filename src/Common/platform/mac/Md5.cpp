// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma clang diagnostic ignored "-Wunused-private-field"
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#include "Common/platform/Md5.h"

#include <CommonCrypto/CommonDigest.h>

#include <stdexcept>

namespace camel::platform {

namespace {

// A finished hash has no context left, and refuses more, as BCrypt does.
CC_MD5_CTX& contextOf(void* hash) {
    if (!hash) throw std::runtime_error("MD5 already finished");
    return *static_cast<CC_MD5_CTX*>(hash);
}

} // namespace

Md5::Md5() : hash_(new CC_MD5_CTX) {
    CC_MD5_Init(&contextOf(hash_));
}

Md5::~Md5() {
    delete static_cast<CC_MD5_CTX*>(hash_);
}

void Md5::update(const void* data, size_t len) {
    auto bytes = static_cast<const uint8_t*>(data);
    while (len) {
        const auto chunk = CC_LONG(len > 0x40000000 ? 0x40000000 : len);
        CC_MD5_Update(&contextOf(hash_), bytes, chunk);
        bytes += chunk;
        len -= chunk;
    }
}

std::array<uint8_t, 16> Md5::finish() {
    std::array<uint8_t, 16> digest{};
    CC_MD5_Final(digest.data(), &contextOf(hash_));
    delete static_cast<CC_MD5_CTX*>(hash_);
    hash_ = nullptr;
    return digest;
}

} // namespace camel::platform
