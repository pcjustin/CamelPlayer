// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>

#include "Common/platform/Sockets.h"

using namespace camel;
using namespace std::chrono_literals;

TEST(SocketWait, AFailedWaitTakesItsTimeSoALoopAroundItDoesNotSpin) {
    const platform::SocketsInUse sockets;
    const auto start = std::chrono::steady_clock::now();
    EXPECT_TRUE(platform::pollReadable({platform::kNoSocket}, 100ms).empty());
    EXPECT_GE(std::chrono::steady_clock::now() - start, 90ms);
}

TEST(SocketWait, ClosingAListenerEndsTheWaitForAConnection) {
    const platform::SocketsInUse sockets;
    for (int round = 0; round < 500; ++round) {
        const platform::Socket listener = platform::openTcp();
        ASSERT_FALSE(platform::bindTo(listener, {platform::kLoopbackAddress, 0}));
        ASSERT_TRUE(platform::listenAt(listener, 1));
        std::atomic<bool> entering = false;
        platform::Socket first = platform::kNoSocket, accepted = listener;
        std::thread acceptor([&] {
            first = platform::acceptFrom(listener);
            entering = true;
            accepted = platform::acceptFrom(listener);
        });
        const platform::Socket caller = platform::openTcp();
        EXPECT_EQ(platform::connectWithin(caller, *platform::boundTo(listener), 5s), platform::Reach::Connected);
        while (!entering) std::this_thread::yield();
        platform::closeSocket(listener);
        acceptor.join();
        platform::closeSocket(caller);
        platform::closeSocket(first);
        ASSERT_NE(first, platform::kNoSocket);
        ASSERT_EQ(accepted, platform::kNoSocket);
    }
}
