// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

#include "Common/platform/Folders.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Process.h"
#include "Common/platform/Secrets.h"
#include "FakeHttp.h"
#include "MacApp/Bridge/ServerBridge.h"
#include "MacApp/Bridge/UpdateBridge.h"
#include "OutputBridge/PaceCheck.h"
#include "Server/Library/LibraryScanner.h"
#include "Server/Library/LibraryText.h"
#include "Server/Network/AirPlay.h"
#include "Server/Playback/LocalServer.h"
#include "Server/Remote/ApiServer.h"
#include "Server/Remote/Discovery.h"
#include "Server/Remote/RemoteAccess.h"
#include "TestUtil.h"
#include "UpdatePackage.h"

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
            LibraryTextIndex(store).waitIdle();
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
    EXPECT_EQ(std::string(bridge_->album(id + 1, {}).fault.detail), "unknown or unavailable album");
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
    EXPECT_EQ(reasonKey(DeviceNotFound, "", Backend::HQPlayer), "Error_HQPlayerLost");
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

TEST_F(ServerBridgeTest, AFolderIsReadOneFileAtATimeAndTellsWhatItHolds) {
    const auto root = bridge_->libraryRoots().value->front().id;
    EXPECT_EQ(bridge_->rootContents(root).value->tracks, 1);
    const bool before = bridge_->libraryRoots().value->front().oneAtATime;
    ASSERT_TRUE(bridge_->setOneAtATime(root, !before).value);
    EXPECT_EQ(bridge_->libraryRoots().value->front().oneAtATime, !before);
    ASSERT_TRUE(bridge_->checkFilesMonthly(true).value);
    EXPECT_TRUE(bridge_->fileCheck().value->monthly);
    EXPECT_TRUE(bridge_->fileProblems().value->empty());
    EXPECT_TRUE(bridge_->loudnessProgress().value);
    EXPECT_TRUE(bridge_->scanProgress().value);
}

TEST_F(ServerBridgeTest, TheDiagnosticBundleIsWrittenWhereAsked) {
    const auto file = dir_ / "bundle.zip";
    ASSERT_TRUE(bridge_->writeDiagnostics(utf8Of(file), false, "test").value);
    EXPECT_GT(std::filesystem::file_size(file), 0U);
    EXPECT_FALSE(bridge_->writeDiagnostics(utf8Of(dir_ / "missing" / "bundle.zip"), false, "test").value);
}

TEST_F(ServerBridgeTest, AnotherComputersCamelPlayerIsPairedWithAndControlled) {
    ASSERT_EQ(setenv("CAMELPLAYER_KEY", "CamelPlayerTests.MacRoles", 1), 0);
    ASSERT_EQ(setenv("CAMELPLAYER_DATA", (dir_ / "control").c_str(), 1), 0);
    std::filesystem::create_directories(dir_ / "control");
    const RemoteAccess::Options options{.data = dir_, .name = "Music Mac", .port = 0, .loopbackOnly = true, .announce = false};
    const ServerBridge plays(server_, std::make_shared<RemoteAccess>(*server_, options));
    EXPECT_TRUE(plays.filesHere());
    EXPECT_FALSE(plays.pairedDevices().value);
    Command allow;
    allow.kind = CommandKind::ApplySettings;
    allow.settings = plays.snapshot().settings;
    allow.settings->allowControl = true;
    ASSERT_TRUE(plays.submit(allow).value);
    const auto reach = plays.reach();
    ASSERT_FALSE(reach.empty());

    ControlledServer target{.host = "127.0.0.1", .port = uint16_t(std::stoi(reach.substr(reach.rfind(':') + 1)))};
    const auto first = pairWith(target, "Study", "");
    ASSERT_TRUE(first.value) << first.fault.detail;
    EXPECT_EQ(first.value->refused, "");
    EXPECT_EQ(first.value->server.name, "Music Mac");
    EXPECT_EQ(first.value->server.id, serverIdIn(dir_));
    EXPECT_FALSE(*plays.codeRequired().value);
    ASSERT_TRUE(plays.requireCode(true).value);
    EXPECT_TRUE(*plays.codeRequired().value);
    EXPECT_EQ(pairWith(target, "Kitchen", "").value->refused, "codeNeeded");
    EXPECT_EQ(pairWith(target, "Kitchen", "000000").value->refused, "wrongCode");
    const auto code = plays.pairingCode();
    ASSERT_TRUE(code.value) << code.fault.detail;
    EXPECT_EQ(pairWith(target, "Kitchen", *code.value).value->refused, "");
    EXPECT_EQ(pairWith(first.value->server, "Study", "").value->refused, "");

    ASSERT_TRUE(saveRole(Role::Control, first.value->server).value);
    EXPECT_EQ(ownSettings().controlled.name, "Music Mac");
    {
        const auto opened = openServer();
        ASSERT_TRUE(opened.value) << opened.fault.detail;
        const auto& controls = *opened.value;
        EXPECT_FALSE(controls.filesHere());
        EXPECT_EQ(controls.linkState(), LinkState::Connected);
        EXPECT_EQ(controls.serverName(), "Music Mac");
        EXPECT_EQ(controls.libraryRoots().value->front().name, "music");
        const auto folders = controls.serverFolders(dir_.string());
        ASSERT_TRUE(folders.value) << folders.fault.detail;
        EXPECT_EQ(std::ranges::count(*folders.value, "music", &ServerFolder::name), 1);
        EXPECT_FALSE(controls.serverFolders((dir_ / "none").string()).value);

        EXPECT_TRUE(*controls.codeRequired().value);
        const auto devices = controls.pairedDevices();
        ASSERT_EQ(devices.value->size(), 2u);
        const auto own = std::ranges::find(*devices.value, true, &PairedDevice::own);
        ASSERT_NE(own, devices.value->end());
        EXPECT_TRUE(own->connected);
        EXPECT_EQ(controls.renameDevice("Study").value, own->name == "Study" ? "" : "Study (2)");
        EXPECT_EQ(controls.renameDevice("Garden").value, "");
        EXPECT_EQ(std::ranges::count(*plays.pairedDevices().value, "Garden", &PairedDevice::name), 1);

        EXPECT_TRUE(plays.revokeDevice(controls.ownDevice()).value);
        for (int i = 0; i < 100 && controls.linkState() != LinkState::Refused; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        EXPECT_EQ(controls.linkState(), LinkState::Refused);
        controls.shutdown();
    }
    EXPECT_EQ(openServer().fault.kind, FaultKind::NotPaired);
    ASSERT_TRUE(saveRole(Role::Control, pairWith(target, "Attic", *plays.pairingCode().value).value->server).value);
    const auto left = openServer();
    ASSERT_TRUE(left.value) << left.fault.detail;
    plays.shutdown();
    EXPECT_EQ(left.value->dataRecovery().settings, SettingsRecovery::None);
    left.value->shutdown();
    EXPECT_EQ(openServer().fault.kind, FaultKind::Unreached);
    unsetenv("CAMELPLAYER_DATA");
    unsetenv("CAMELPLAYER_KEY");
}

TEST_F(ServerBridgeTest, PairingTellsWhichSideNeedsAnUpdate) {
    ASSERT_EQ(setenv("CAMELPLAYER_KEY", "CamelPlayerTests.MacRoles", 1), 0);
    ASSERT_EQ(setenv("CAMELPLAYER_DATA", (dir_ / "control").c_str(), 1), 0);
    std::filesystem::create_directories(dir_ / "control");
    const auto refusedBy = [&](uint32_t version) {
        ApiServer::Options served;
        served.port = 0;
        served.loopbackOnly = true;
        served.apiMin = served.apiMax = version;
        served.appVersion = "0.6.4";
        ApiServer api(*server_, served);
        return pairWith({.host = "127.0.0.1", .port = api.port()}, "Study", "").fault;
    };
    const auto newer = refusedBy(kApiVersion + 1), older = refusedBy(kApiVersion - 1);
    EXPECT_EQ(newer.kind, FaultKind::ThisTooOld);
    EXPECT_EQ(older.kind, FaultKind::ServerTooOld);
    EXPECT_EQ(older.detail, "0.6.4");
    unsetenv("CAMELPLAYER_DATA");
    unsetenv("CAMELPLAYER_KEY");
}

TEST_F(ServerBridgeTest, AServerOfAnOlderReleaseIsPairedToBeUpdated) {
    ASSERT_EQ(setenv("CAMELPLAYER_KEY", "CamelPlayerTests.MacRoles", 1), 0);
    ASSERT_EQ(setenv("CAMELPLAYER_DATA", (dir_ / "control").c_str(), 1), 0);
    std::filesystem::create_directories(dir_ / "control");
    ApiServer::Options served;
    served.port = 0;
    served.loopbackOnly = true;
    served.serverId = "older-server";
    served.appVersion = "0.5.0";
    ApiServer api(*server_, served);
    for (int i = 0; i < 2; ++i) {
        const auto paired = pairWith({.id = "older-server", .host = "127.0.0.1", .port = api.port()}, "Study", "");
        ASSERT_TRUE(paired.value) << paired.fault.detail;
        ASSERT_TRUE(saveRole(Role::Control, paired.value->server).value);
    }
    const auto opened = openServer();
    EXPECT_EQ(opened.fault.kind, FaultKind::ServerTooOld);
    EXPECT_EQ(opened.fault.detail, "0.5.0");
    const auto updating = openToUpdate();
    ASSERT_TRUE(updating.value) << updating.fault.detail;
    EXPECT_EQ(updating.value->linkState(), LinkState::Connected);
    EXPECT_EQ(updating.value->serverVersion(), "0.5.0");
    updating.value->shutdown();
    unsetenv("CAMELPLAYER_DATA");
    unsetenv("CAMELPLAYER_KEY");
}

TEST_F(ServerBridgeTest, AServerFoundAtAnotherAddressInAnOlderReleaseIsUpdatedThere) {
    ASSERT_EQ(setenv("CAMELPLAYER_KEY", "CamelPlayerTests.MacRoles", 1), 0);
    ASSERT_EQ(setenv("CAMELPLAYER_DATA", (dir_ / "control").c_str(), 1), 0);
    std::filesystem::create_directories(dir_ / "control");
    ApiServer::Options served;
    served.port = 0;
    served.serverId = "moved-server-" + std::to_string(platform::processId());
    served.appVersion = "0.5.0";
    ApiServer api(*server_, served);
    const ServerAnnouncer announcer({served.serverId, "Moved", api.port()});
    auto paired = pairWith({.host = "127.0.0.1", .port = api.port()}, "Study", "");
    ASSERT_TRUE(paired.value) << paired.fault.detail;
    paired.value->server.port = 1;
    ASSERT_TRUE(saveRole(Role::Control, paired.value->server).value);
    auto kind = FaultKind::Unreached;
    for (int i = 0; i < 3 && kind == FaultKind::Unreached; ++i) kind = openServer().fault.kind;
    EXPECT_EQ(kind, FaultKind::ServerTooOld);
    EXPECT_EQ(ownSettings().controlled.port, api.port());
    const auto updating = openToUpdate();
    ASSERT_TRUE(updating.value) << updating.fault.detail;
    EXPECT_EQ(updating.value->serverVersion(), "0.5.0");
    updating.value->shutdown();
    unsetenv("CAMELPLAYER_DATA");
    unsetenv("CAMELPLAYER_KEY");
}

TEST(SettingsBridge, SettingsReadBeforeTheServerOpensThrowNothingAtSwift) {
    const auto dir = testutil::tempDir() / "own-settings";
    std::filesystem::create_directories(dir);
    ASSERT_EQ(setenv("CAMELPLAYER_DATA", dir.c_str(), 1), 0);
    const auto theme = [&](const std::string& file) {
        std::ofstream(dir / "settings.json") << file;
        return ownSettings().theme;
    };
    EXPECT_EQ(theme(R"({"schema": 5, "theme": "black"})"), Theme::Black);
    EXPECT_EQ(theme(R"({"schema": 9999, "theme": "black"})"), Theme::System);
    EXPECT_EQ(theme("{ not json"), Theme::System);
    unsetenv("CAMELPLAYER_DATA");
    std::filesystem::remove_all(dir);
}

TEST(SettingsBridge, AnOutputNotInUseKeepsItsOwnSettings) {
    server::DeviceCatalog devices;
    devices.revision = 1;
    devices.coreaudio = {{.id = "dac", .name = "A DAC"}, {.id = "amp", .name = "An amplifier"}};
    const auto settings = withOutput(settingsDto(newSettings()), Backend::CoreAudio, "dac", devices);

    auto edited = outputSettings(settings, Backend::CoreAudio, "amp", devices);
    edited.coreaudio.shared = true;
    edited.crossfeed.enabled = true;
    edited.autoplay = false;
    edited.autoplaySimilar = false;
    const auto kept = withOutputSettings(settings, edited, Backend::CoreAudio, "amp", devices);
    EXPECT_EQ(kept.coreaudio.deviceId, "dac");
    EXPECT_FALSE(kept.coreaudio.shared);
    EXPECT_FALSE(kept.crossfeed.enabled);
    EXPECT_TRUE(kept.autoplay);
    EXPECT_TRUE(kept.autoplaySimilar);
    const auto read = outputSettings(kept, Backend::CoreAudio, "amp", devices);
    EXPECT_TRUE(read.coreaudio.shared);
    EXPECT_TRUE(read.crossfeed.enabled);
    EXPECT_FALSE(read.autoplay);
    EXPECT_FALSE(read.autoplaySimilar);
    EXPECT_TRUE(withDspOf(settings, read).crossfeed.enabled);
    EXPECT_FALSE(withoutDsp(read).crossfeed.enabled);
    auto shaped = read;
    shaped.eq.enabled = true;
    shaped.eq.bands.resize(1);
    shaped.eq.bands[0].gainDb = 3;
    const auto off = withDspOff(shaped);
    EXPECT_FALSE(off.eq.enabled || off.crossfeed.enabled);
    ASSERT_EQ(off.eq.bands.size(), 1u);
    EXPECT_EQ(off.eq.bands[0].gainDb, 3);

    const auto delayed = withGroupDelay(settings, Backend::CoreAudio, "amp", 9000);
    EXPECT_EQ(groupDelay(delayed, Backend::CoreAudio, "amp"), SavedOutput::kMaxGroupDelayMs);
    EXPECT_EQ(groupDelay(settings, Backend::CoreAudio, "amp"), 0);
}

TEST(SettingsBridge, TwoOutputsOnDoNotShareAName) {
    server::DeviceCatalog devices;
    devices.revision = 1;
    devices.coreaudio = {{.id = "one", .name = "DAC"}, {.id = "two", .name = "DAC"}};
    const auto settings = withOutput(settingsDto(newSettings()), Backend::CoreAudio, "one", devices);
    const auto row = [&](const SettingsDto& s, const std::string& id) {
        for (const auto& found : outputRows(s, devices))
            if (found.backend == Backend::CoreAudio && found.id == id) return found;
        return OutputRow{};
    };
    const auto two = row(settings, "two");
    ASSERT_TRUE(nameTaken(outputRows(settings, devices), two));
    const auto name = freeName(outputRows(settings, devices), two);
    EXPECT_EQ(name, "DAC (2)");
    const auto on = withOutputEnabled(withOutputName(settings, two, name, devices), two, true, devices);
    EXPECT_TRUE(row(on, "two").enabled);
    EXPECT_FALSE(nameTaken(outputRows(on, devices), row(on, "two")));
}

TEST(SettingsBridge, AnHQPlayerIsAddedByItsAddress) {
    EXPECT_EQ(hqplayerAddress("", "4321"), "localhost:4321");
    EXPECT_EQ(hqplayerAddress("fe80::1", "4321"), "[fe80::1]:4321");
    EXPECT_EQ(hqplayerAddress("music-pc.local", "4321"), "music-pc.local:4321");
    EXPECT_EQ(hqplayerAddress("bad host!", "4321"), "");
    EXPECT_FALSE(isPort("0"));
    EXPECT_FALSE(isPort("70000"));
    EXPECT_FALSE(isPort("x"));
    const auto added = withHQPlayer(settingsDto(newSettings()), "study:4321", {});
    const auto found = std::ranges::find(added.outputs, Backend::HQPlayer, &SavedOutput::backend);
    ASSERT_NE(found, added.outputs.end());
    EXPECT_EQ(found->name, "study");
    EXPECT_TRUE(found->enabled);
}

TEST(SettingsBridge, TheDspsOrderAndWhatItDoes) {
    auto settings = settingsDto(newSettings());
    EXPECT_EQ(dspSummary(settings, 44100).key, "Dsp_Off");
    settings.volume = {.mode = VolumeMode::Software, .db = -6};
    EXPECT_EQ(dspSummary(settings, 44100).key, "Dsp_OffLevelled");
    settings.eq.enabled = true;
    EXPECT_EQ(dspSummary(settings, 44100).key, "Dsp_FlatLevelled");
    settings.eq.bands.front().gainDb = 6;
    const auto boosted = dspSummary(settings, 44100);
    EXPECT_EQ(boosted.key, "Dsp_Headroom");
    EXPECT_NEAR(boosted.attenuationDb, 6, 0.2);

    EXPECT_TRUE(dspOrderIsDefault(withDspMoved(settings, audio::DspNode::Eq, false)));
    const auto moved = withDspMoved(settings, audio::DspNode::Eq, true);
    EXPECT_EQ(moved.dspOrder[1], audio::DspNode::Eq);
    EXPECT_TRUE(dspOrderIsDefault(withDefaultDspOrder(moved)));
}

TEST(SettingsBridge, TheDataMovesAndIsEmptied) {
    ASSERT_EQ(setenv("CAMELPLAYER_KEY", "CamelPlayerTests.MacMove", 1), 0);
    const auto dir = testutil::tempDir() / "mac-move";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir / "from");
    std::ofstream(dir / "from" / "settings.json") << "{}";
    const auto from = (dir / "from").string(), to = (dir / "to").string();
    EXPECT_EQ(moveLeft(from), "");
    ASSERT_TRUE(leaveMovePending(from, to));
    EXPECT_EQ(moveLeft(from), to);
    const auto moved = moveData(from, to);
    EXPECT_EQ(moved.failure, "");
    EXPECT_TRUE(std::filesystem::exists(dir / "to" / "settings.json"));
    EXPECT_FALSE(std::filesystem::exists(dir / "from"));

    EXPECT_EQ(carryOutReset(to), "");
    std::ofstream(dir / "to" / "reset-pending") << 1;
    EXPECT_NE(carryOutReset(to), "");
    EXPECT_TRUE(std::filesystem::is_empty(dir / "to"));
    chooseDataFolder({});
    unsetenv("CAMELPLAYER_KEY");
    std::filesystem::remove_all(dir);
}

TEST(SettingsBridge, SecretsAreReadAfterTheDataMoves) {
    const std::string home = std::getenv("HOME");
    const auto dir = testutil::tempDir() / "mac-secrets";
    std::filesystem::remove_all(dir);
    ASSERT_EQ(setenv("CAMELPLAYER_KEY", "CamelPlayerTests.MacSecrets", 1), 0);
    ASSERT_EQ(setenv("HOME", dir.c_str(), 1), 0);
    const auto usual = defaultDataFolder();
    std::filesystem::create_directories(usual);
    std::ofstream(usual / "settings.json") << "{}";
    const auto sealed = platform::sealedForThisUser("token", {});
    EXPECT_EQ(moveData(usual.string(), (dir / "to").string()).failure, "");
    EXPECT_EQ(platform::openedForThisUser(sealed), "token");
    platform::sealedForThisUser("another", {});
    EXPECT_EQ(moveData((dir / "to").string(), usual.string()).failure, "");
    EXPECT_EQ(platform::openedForThisUser(sealed), "token");
    chooseDataFolder({});
    setenv("HOME", home.c_str(), 1);
    unsetenv("CAMELPLAYER_KEY");
    std::filesystem::remove_all(dir);
}

TEST(SettingsBridge, AFolderChosenOnADriveNotConnectedIsNoDataFolder) {
    ASSERT_EQ(setenv("CAMELPLAYER_KEY", "CamelPlayerTests.MacMissing", 1), 0);
    const char* measured = std::getenv("CAMELPLAYER_DATA");
    const std::string kept = measured ? measured : "";
    unsetenv("CAMELPLAYER_DATA");
    const auto dir = testutil::tempDir() / "mac-missing";
    std::filesystem::remove_all(dir);
    ASSERT_TRUE(chooseDataFolder(dir));
    EXPECT_EQ(dataFolder(), "");
    EXPECT_EQ(dataFolderChosen(), dir.string());
    std::filesystem::create_directories(dir);
    EXPECT_EQ(dataFolder(), dir.string());
    chooseDataFolder({});
    EXPECT_EQ(dataFolderChosen(), "");
    if (!kept.empty()) setenv("CAMELPLAYER_DATA", kept.c_str(), 1);
    unsetenv("CAMELPLAYER_KEY");
    std::filesystem::remove_all(dir);
}

TEST(UpdateBridge, CancellingWhileThePackageIsUnpackedInstallsNothing) {
    testutil::FakeHttp github;
    const auto dir = testutil::tempDir() / "update-cancel";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::string temp = std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "";
    setenv("CAMELPLAYER_UPDATE_URL", github.base().c_str(), 1);
    setenv("TMPDIR", dir.c_str(), 1);
    github.route("/zip",
                 testutil::makePackage(dir / "source.dmg", {{testutil::packageEntry(updatefiles::kPlayer), "new"},
                                                            {testutil::packageEntry(updatefiles::kManifest), "the list"}}));
    github.route("/sums", server::update::sha256File(dir / "source.dmg") + "  package\n");
    const server::update::Release release{"0.1.1", {}, "package", github.base() + "/zip", github.base() + "/sums"};
    const Download whole;
    EXPECT_TRUE(whole.run(release).value) << "not cancelled";
    const Download download;
    std::thread cancels([&] {
        while (download.percent() < 100) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        download.cancel();
    });
    const auto prepared = download.run(release);
    cancels.join();
    EXPECT_FALSE(prepared.value);
    EXPECT_EQ(prepared.fault.kind, FaultKind::Cancelled);
    unsetenv("CAMELPLAYER_UPDATE_URL");
    temp.empty() ? unsetenv("TMPDIR") : setenv("TMPDIR", temp.c_str(), 1);
    std::filesystem::remove_all(dir);
}

TEST(UpdateBridge, ACheckKeepsADownloadWaitingToBeInstalled) {
    const testutil::FakeHttp github;
    const auto dir = testutil::tempDir() / "update-bridge";
    std::filesystem::create_directories(dir);
    const std::string temp = std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "";
    setenv("CAMELPLAYER_UPDATE_URL", github.base().c_str(), 1);
    setenv("CAMELPLAYER_DATA", dir.c_str(), 1);
    setenv("TMPDIR", dir.c_str(), 1);
    sameRelease();
    const auto file = server::update::tempDirectory() / "download";
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file) << "files";
    newerRelease();
    EXPECT_TRUE(std::filesystem::exists(file));
    unsetenv("CAMELPLAYER_UPDATE_URL");
    unsetenv("CAMELPLAYER_DATA");
    temp.empty() ? unsetenv("TMPDIR") : setenv("TMPDIR", temp.c_str(), 1);
    std::filesystem::remove_all(dir);
}
