// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>

#include "MacApp/Bridge/ServerBridge.h"
#include "Server/Library/LibraryScanner.h"
#include "Server/Playback/LocalServer.h"
#include "TestUtil.h"

using namespace camel;
using namespace camel::mac;
using namespace camel::server;

namespace {

class ServerBridgeTest : public testing::Test {
protected:
    void SetUp() override {
        std::filesystem::remove_all(dir_);
        std::filesystem::create_directories(dir_ / "music");
        std::filesystem::copy_file(testutil::testFile("16-44.1k"), dir_ / "music" / "one.flac");
        {
            LibraryStore store(dir_);
            LibraryScanner scanner(store);
            ASSERT_TRUE(scanner.scan(scanner.addRoot(dir_ / "music")).complete);
        }
        server_ = std::make_shared<LocalServer>(Settings{}, dir_ / "settings.json");
        bridge_.emplace(server_);
    }
    void TearDown() override {
        bridge_.reset();
        server_.reset();
        std::filesystem::remove_all(dir_);
    }

    TrackRowsOutcome rows(int64_t limit, Revision revision = {}, const CancellationToken& token = {}) {
        return bridge_->trackRows(TrackSort::Title, false, {}, 0, limit, revision, token);
    }

    const std::filesystem::path dir_ = testutil::tempDir() / "server-bridge";
    std::shared_ptr<LocalServer> server_;
    std::optional<ServerBridge> bridge_;
};

} // namespace

TEST_F(ServerBridgeTest, TheFoldersAndAnOutputChosen) {
    const auto roots = bridge_->libraryRoots();
    ASSERT_TRUE(roots.value) << roots.fault.detail;
    ASSERT_EQ(roots.value->size(), 1u);
    EXPECT_EQ(roots.value->front().name, "music");
    server::DeviceCatalog devices;
    devices.coreaudio.push_back({.id = "dac", .name = "A DAC"});
    const auto settings = withOutput(bridge_->snapshot().settings, Backend::CoreAudio, "dac", devices);
    EXPECT_EQ(settings.backend, Backend::CoreAudio);
    EXPECT_EQ(settings.coreaudio.deviceId, "dac");
}

TEST_F(ServerBridgeTest, APageCarriesItsRowsAndRevision) {
    const auto page = rows(100);
    ASSERT_TRUE(page.value) << page.fault.detail;
    EXPECT_EQ(page.fault.kind, FaultKind::None);
    EXPECT_EQ(page.value->total, 1);
    ASSERT_EQ(page.value->tracks.size(), 1u);
    EXPECT_TRUE(rows(100, page.value->revision).value);
}

TEST_F(ServerBridgeTest, WhatThrowsComesBackAsAFault) {
    const auto revision = rows(100).value->revision;
    const auto changed = rows(100, revision + 1);
    EXPECT_FALSE(changed.value);
    EXPECT_EQ(changed.fault.kind, FaultKind::Changed);

    CancellationToken token;
    token.cancel();
    EXPECT_EQ(rows(100, {}, token).fault.kind, FaultKind::Cancelled);

    const auto refused = rows(0);
    EXPECT_FALSE(refused.value);
    EXPECT_EQ(refused.fault.kind, FaultKind::Other);
    EXPECT_FALSE(refused.fault.detail.empty());
    EXPECT_EQ(bridge_->playlistItems(404, 0, 10).fault.kind, FaultKind::Other);
}

TEST_F(ServerBridgeTest, NoPictureIsNeitherAValueNorAFault) {
    ArtworkRequest request;
    request.id = 404;
    const auto none = bridge_->artwork(request, {});
    EXPECT_FALSE(none.value);
    EXPECT_EQ(none.fault.kind, FaultKind::None) << none.fault.detail;
}

TEST_F(ServerBridgeTest, EventsReachTheListenerUntilItEnds) {
    std::atomic<uint64_t> last = 0;
    bridge_->listen(&last, [](void* context, const Snapshot* snapshot) {
        static_cast<std::atomic<uint64_t>*>(context)->store(snapshot->command.id);
    });
    Command shuffle;
    shuffle.kind = CommandKind::SetShuffle;
    shuffle.shuffle = true;
    const auto first = bridge_->submit(shuffle);
    ASSERT_TRUE(first.value) << first.fault.detail;
    server_->waitIdle();
    EXPECT_EQ(last, first.value->id);
    EXPECT_TRUE(bridge_->snapshot().queue.shuffle);

    bridge_->listen(nullptr, nullptr);
    ASSERT_TRUE(bridge_->submit(shuffle).value);
    server_->waitIdle();
    EXPECT_EQ(last, first.value->id);
}
