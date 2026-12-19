// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>

#include "MacApp/Bridge/ServerBridge.h"
#include "OutputBridge/PaceCheck.h"
#include "Server/Library/LibraryScanner.h"
#include "Server/Network/AirPlay.h"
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

TEST_F(ServerBridgeTest, AnAlbumItsPlaceAndItsInitial) {
    const auto track = rows(1).value->tracks.front();
    const auto albums = bridge_->albums(AlbumSort::Title, false, {}, 0, 10, {}, {});
    ASSERT_TRUE(albums.value) << albums.fault.detail;
    ASSERT_EQ(albums.value->albums.size(), 1u);
    const auto id = albums.value->albums.front().id;
    const auto album = bridge_->album(id, {});
    ASSERT_TRUE(album.value) << album.fault.detail;
    EXPECT_EQ(album.value->tracks.size(), 1u);
    EXPECT_EQ(bridge_->album(id + 1, {}).fault.kind, FaultKind::Other);
    EXPECT_EQ(bridge_->albumPosition(AlbumSort::Title, false, {}, id, {}).value, 0);
    EXPECT_EQ(bridge_->albumPosition(AlbumSort::Title, false, {}, id + 1, {}).value, -1);
    EXPECT_EQ(bridge_->trackPosition(TrackSort::Title, false, {}, track.track.file, {}).value, 0);
    EXPECT_EQ(bridge_->trackPosition(TrackSort::Title, false, {}, track.track.file + 1, {}).value, -1);
    const auto initials = bridge_->albumInitials(AlbumSort::Title, false, {});
    ASSERT_TRUE(initials.value) << initials.fault.detail;
    EXPECT_EQ(initials.value->size(), 1u);
    const auto credits = bridge_->creditParts({"One; Two"}, {});
    ASSERT_TRUE(credits.value) << credits.fault.detail;
    ASSERT_EQ(credits.value->size(), 1u);
    EXPECT_EQ(credits.value->front().size(), 3u);
}

TEST_F(ServerBridgeTest, APlaylistIsMadeEditedExportedAndUndone) {
    const auto path = rows(1).value->tracks.front().path;
    const Sources one{{.kind = PlaylistSource::Kind::Path, .value = path}};
    const auto made = bridge_->createPlaylist("Evening", one);
    ASSERT_TRUE(made.value) << made.fault.detail;
    EXPECT_EQ(made.value->added, 1);
    const auto id = made.value->playlist;

    const auto renamed = bridge_->editPlaylist({.playlist = id, .revision = made.value->revision, .name = "Night"});
    ASSERT_TRUE(renamed.value) << renamed.fault.detail;
    EXPECT_EQ(bridge_->playlists().value->front().name, "Night");
    EXPECT_FALSE(bridge_->editPlaylist({.playlist = id, .revision = made.value->revision, .name = "Late"}).value);

    const auto file = (dir_ / "night.m3u8").string();
    ASSERT_TRUE(bridge_->exportPlaylist(id, file).value);
    const auto imported = bridge_->importPlaylist(file);
    ASSERT_TRUE(imported.value) << imported.fault.detail;
    EXPECT_EQ(imported.value->added, 1);
    EXPECT_EQ(bridge_->playlists().value->size(), 2u);
    ASSERT_TRUE(bridge_->undoPlaylist(imported.value->undo).value);
    EXPECT_EQ(bridge_->playlists().value->size(), 1u);
}

TEST_F(ServerBridgeTest, ThePlayingTrackIsTheQueuesUntilPlaybackStops) {
    auto snapshot = bridge_->snapshot();
    QueueEntry entry{7, TrackSource("/music/one.flac")};
    entry.file = 5;
    snapshot.queue.entries = {entry};
    snapshot.queueEntryId = 7;
    snapshot.playback.state = PlaybackState::Paused;
    EXPECT_EQ(playingTrack(snapshot).file, 5);
    EXPECT_TRUE(playingTrack(snapshot).paused);
    snapshot.playback.state = PlaybackState::Stopped;
    EXPECT_EQ(playingTrack(snapshot).file, 0);
}

TEST_F(ServerBridgeTest, AnErrorIsNamedByThePlayersReasonWhereItHasOne) {
    using enum audio::ErrorCode;
    EXPECT_EQ(errorKey(DeviceInUse), "Error_DeviceInUse");
    EXPECT_EQ(reasonKey(DeviceInUse, "", Backend::CoreAudio), "");
    EXPECT_EQ(reasonKey(DeviceInUse, "", Backend::Network), "Error_PlayerInUse");
    EXPECT_EQ(reasonKey(DeviceInUse, "", Backend::HQPlayer), "Error_HQPlayerInUse");
    EXPECT_EQ(reasonKey(AccessDenied, "", Backend::AirPlay), "Error_ReceiverRefuses");
    EXPECT_EQ(reasonKey(AccessDenied, std::string(airplay::kNotAllowedOnReceiver), Backend::AirPlay), "Error_ReceiverNotAllowed");
    EXPECT_EQ(reasonKey(DriverError, std::string(audio::kDeviceRunsFast), Backend::CoreAudio), "Error_DeviceRunsFast");
}

TEST_F(ServerBridgeTest, AWaveformNotMadeIsNeitherAValueNorAFault) {
    const auto none = bridge_->waveform("/music/none.flac");
    EXPECT_FALSE(none.value);
    EXPECT_EQ(none.fault.kind, FaultKind::None);
}

TEST_F(ServerBridgeTest, TheQueueIsSavedAsAPlaylist) {
    Command add{.kind = CommandKind::QueueAdd};
    add.sources.emplace_back((dir_ / "music" / "one.flac").string());
    bridge_->submit(add);
    ASSERT_TRUE(bridge_->waitIdle().value);
    const auto entries = bridge_->snapshot().queue.entries;
    ASSERT_EQ(entryIds(entries).size(), 1u);
    EXPECT_EQ(placeOf(entries, entryIds(entries).front()), 0);
    EXPECT_EQ(placeOf(entries, 404), -1);
    const auto saved = bridge_->saveQueue("Queue", "");
    ASSERT_TRUE(saved.value) << saved.fault.detail;
    EXPECT_EQ(saved.value->added, 1);
}
