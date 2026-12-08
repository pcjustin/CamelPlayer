// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <chrono>

#include "Common/platform/Sockets.h"

using namespace camel;
using namespace std::chrono_literals;

TEST(SocketWait, AFailedWaitTakesItsTimeSoALoopAroundItDoesNotSpin) {
    const platform::SocketsInUse sockets;
    const auto start = std::chrono::steady_clock::now();
    EXPECT_TRUE(platform::pollReadable({platform::kNoSocket}, 100ms).empty());
    EXPECT_GE(std::chrono::steady_clock::now() - start, 90ms);
}
