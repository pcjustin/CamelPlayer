// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Sha256.h"

#include <windows.h>
#include <bcrypt.h>
#include <wil/resource.h>

#include <stdexcept>

namespace camel::platform {

struct Sha256::State {
    wil::unique_bcrypt_algorithm algorithm;
    wil::unique_bcrypt_hash hash;
};

Sha256::Sha256() : state_(std::make_unique<State>()) {
    if (BCryptOpenAlgorithmProvider(state_->algorithm.put(), BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0 ||
        BCryptCreateHash(state_->algorithm.get(), state_->hash.put(), nullptr, 0, nullptr, 0, 0) != 0)
        throw std::runtime_error("cannot initialize SHA-256");
}

Sha256::~Sha256() = default;

void Sha256::update(const void* data, size_t size) {
    if (BCryptHashData(state_->hash.get(), static_cast<PUCHAR>(const_cast<void*>(data)), ULONG(size), 0) != 0)
        throw std::runtime_error("SHA-256 update failed");
}

std::array<uint8_t, 32> Sha256::finish() {
    std::array<uint8_t, 32> digest{};
    if (BCryptFinishHash(state_->hash.get(), digest.data(), ULONG(digest.size()), 0) != 0)
        throw std::runtime_error("SHA-256 finish failed");
    return digest;
}

} // namespace camel::platform
