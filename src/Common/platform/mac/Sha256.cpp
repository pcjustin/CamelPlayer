// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Sha256.h"

#include <CommonCrypto/CommonDigest.h>

namespace camel::platform {

struct Sha256::State {
    CC_SHA256_CTX context;
};

Sha256::Sha256() : state_(std::make_unique<State>()) {
    CC_SHA256_Init(&state_->context);
}

Sha256::~Sha256() = default;

void Sha256::update(const void* data, size_t size) {
    auto bytes = static_cast<const uint8_t*>(data);
    while (size) {
        const auto chunk = CC_LONG(size > 0x40000000 ? 0x40000000 : size);
        CC_SHA256_Update(&state_->context, bytes, chunk);
        bytes += chunk;
        size -= chunk;
    }
}

std::array<uint8_t, 32> Sha256::finish() {
    std::array<uint8_t, 32> digest{};
    CC_SHA256_Final(digest.data(), &state_->context);
    return digest;
}

} // namespace camel::platform
