// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>

#include "Common/platform/Sha256.h"

namespace platform = camel::platform;

namespace {

std::string hex(const std::array<uint8_t, 32>& digest) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string text;
    for (const uint8_t byte : digest) {
        text += kDigits[byte >> 4];
        text += kDigits[byte & 15];
    }
    return text;
}

} // namespace

TEST(PlatformSha256, TheDigestIsTheStandardOneHoweverTheDataIsCut) {
    platform::Sha256 empty;
    EXPECT_EQ(hex(empty.finish()), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    const std::string text = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    for (const size_t first : {size_t{0}, size_t{1}, size_t{55}, text.size()}) {
        platform::Sha256 hash;
        hash.update(text.data(), first);
        hash.update(text.data() + first, text.size() - first);
        EXPECT_EQ(hex(hash.finish()), "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    }
}
