// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// JSON form of the Server API (docs/Extension-points.md #4): every field survives a round trip through text, enums are
// stable string IDs, and malformed input is refused.
#include <gtest/gtest.h>

#include <chrono>
#include <stdexcept>
#include <string>

#include "Server/Api/ApiJson.h"
#include "Server/Playback/LocalServer.h"

using namespace camel;
using namespace camel::audio;
using namespace camel::server;
using nlohmann::json;

namespace {

template <class T, class F> T throughText(const T& value, F decode) {
    return decode(json::parse(toJson(value).dump()));
}

Command fullCommand() {
    Command c;
    c.kind = CommandKind::QueueReplace;
    c.source = TrackSource("C:/music/a.flac", {10, 2000});
    SettingsDto settings;
    settings.backend = Backend::Asio;
    settings.convertWhenUnsupported = true;
    settings.wasapi.fixedRate = 96000;
    settings.ks.mode = KsMode::Standard;
    settings.language = "zh-TW";
    settings.lastFileUtf8 = "C:/music/曲.flac";
    c.settings = settings;
    c.frame = 123456;
    c.sources = {TrackSource("C:/music/b.wav"), TrackSource("C:/music/c.m4a", {5, std::nullopt})};
    c.index = 1;
    c.entryIds = {3, 1, 2};
    c.entryId = 7;
    c.rootId = 42;
    c.shuffle = true;
    c.repeat = RepeatMode::One;
    c.automatic = {1};
    return c;
}

Snapshot fullSnapshot() {
    Snapshot s;
    s.revision = 41;
    s.command = {9, 2, 5};
    s.finished = {8, camel::server::Failure{audio::ErrorCode::AccessDenied, "the code is not the receiver's"}};
    s.queueEntryId = 3;
    s.track = TrackSource("C:/music/a.dsf");
    s.queue.revision = 5;
    s.queue.entries = {{3, TrackSource("C:/music/a.dsf")}, {4, TrackSource("C:/music/b.flac", {5, 6})}};
    s.queue.upcomingEntryId = 4;
    s.queue.shuffle = true;
    s.queue.repeat = RepeatMode::All;
    auto& p = s.playback;
    p.state = PlaybackState::Paused;
    p.pathUtf8 = "C:/music/a.dsf";
    p.position = 1000;
    p.total = 200000;
    p.source = SourceInfo{352800, 2, 1, 200000, std::array<uint8_t, 16>{0x00, 0x01, 0xab, 0xff}};
    p.format = AudioFormat::Dsd;
    p.output = DeviceFormat{176400, 2, SampleType::Int24In32};
    OutputPlan plan{{176400, 2, SampleType::Int24In32}};
    plan.duplicate = plan.downmix = plan.resample = plan.widen = plan.reduce = plan.shared = true;
    plan.dsd = DsdPath::Dop;
    plan.gainDb = -6.5;
    plan.volumeDb = -20.0;
    plan.muted = true;
    plan.crossfadeSeconds = 3.5;
    plan.fadeSkip = FadeSkip::Format;
    plan.state = PipelineState::LossySource;
    p.plan = plan;
    p.md5 = Md5State::Verified;
    p.skipped = TrackSkipped{
        2, "Surround mix", ErrorCode::FormatNotSupported, "6 channels", AudioFormat::Flac, SourceInfo{48000, 6, 24, 960000, {}}};
    p.backend = Backend::Ks;
    p.activeBackend = Backend::Ks;
    p.outputMode = "KS · WaveRT event";
    p.outputDetail = "period 10 ms";
    p.outputAdjustments = {"Fixed sample rate: requested 96000 Hz, using 44100 Hz"};
    p.bufferFrames = 512;
    p.underruns = 2;
    p.bufferingSeconds = 37;
    p.waitingForPlayer = true;
    p.playerVolume = 48;
    p.playerMuted = true;
    p.error = ErrorCode::DeviceLost;
    p.errorDetail = "unplugged";
    p.revision = 17;
    s.devices = {8, {{"w1", "Speakers"}}, {{"{CLSID}", "Chord ASIO"}}, {{"k|1", "DAVE"}, {"k|2", "Cirrus"}}};
    s.devices.airplay = {{"800A805D016B", "DMP-A6"}, {"GROUP", "主臥", "refused"}};
    s.commandError = Failure{ErrorCode::FormatNotSupported, "no bit-perfect format", "wasapi:speakers"};
    s.controlPanelOpened = false;
    s.settings.backend = Backend::Wasapi;
    s.settings.wasapi.shared = true;
    s.settings.closeAction = CloseAction::Exit;
    return s;
}

} // namespace

TEST(ApiJson, CommandSurvivesTheRoundTripWithStringIds) {
    const Command c = fullCommand();
    EXPECT_EQ(throughText(c, commandFromJson), c);
    EXPECT_EQ(throughText(Command{}, commandFromJson), Command{});
    const json j = toJson(c);
    EXPECT_EQ(j["kind"], "queueReplace");
    EXPECT_TRUE(j["source"]["decoder"].is_null());
    EXPECT_EQ(j["repeat"], "one");
    EXPECT_EQ(j["settings"]["backend"], "asio");
    EXPECT_TRUE(j["sources"][0]["decoder"].is_null());
    EXPECT_TRUE(j["sources"][1]["end"].is_null());
}

TEST(ApiJson, DecoderNamesOfEarlierVersionsAreReadPast) {
    const Command c = fullCommand();
    json j = toJson(c);
    for (const char* name : {"symphonia", "drflac", "sndfile", "drwav", "mpg123", "dsdnexus", "camel"}) {
        j["source"]["decoder"] = name;
        EXPECT_EQ(commandFromJson(j), c) << name;
    }
}

// A Server of 0.6.1 sends no skipped track; a Control point of a later version still reads its snapshots.
TEST(ApiJson, ASnapshotWithoutASkippedTrackIsRead) {
    json j = toJson(fullSnapshot());
    j["playback"].erase("skipped");
    const auto s = snapshotFromJson(j);
    EXPECT_FALSE(s.playback.skipped);
    EXPECT_EQ(s.playback.pathUtf8, "C:/music/a.dsf");
}

TEST(ApiJson, ThePositionsMomentCrossesAsItsAge) {
    Snapshot s = fullSnapshot();
    const auto taken = std::chrono::steady_clock::now() - std::chrono::milliseconds(40);
    s.playback.positionAt.time = taken;
    json j = toJson(s);
    EXPECT_GE(j["playback"]["positionAgeUs"].get<int64_t>(), 40'000);
    const auto read = snapshotFromJson(j).playback.positionAt;
    ASSERT_TRUE(read.known());
    EXPECT_LT(std::chrono::abs(read.time - taken), std::chrono::milliseconds(5));
    EXPECT_EQ(snapshotFromJson(j), s);

    EXPECT_TRUE(toJson(fullSnapshot())["playback"]["positionAgeUs"].is_null());
    j["playback"].erase("positionAgeUs");
    EXPECT_FALSE(snapshotFromJson(j).playback.positionAt.known());
}

TEST(ApiJson, ASkippedTrackWithoutItsFormatIsRead) {
    json j = toJson(fullSnapshot());
    j["playback"]["skipped"].erase("format");
    j["playback"]["skipped"].erase("source");
    const auto s = snapshotFromJson(j);
    ASSERT_TRUE(s.playback.skipped);
    EXPECT_EQ(s.playback.skipped->title, "Surround mix");
    EXPECT_FALSE(s.playback.skipped->format);
    EXPECT_FALSE(s.playback.skipped->source);
}

TEST(ApiJson, SnapshotAndEventSurviveTheRoundTrip) {
    const Snapshot s = fullSnapshot();
    EXPECT_EQ(throughText(s, snapshotFromJson), s);
    EXPECT_EQ(throughText(Snapshot{}, snapshotFromJson), Snapshot{});
    const Event e{EventKind::CommandCompleted, s};
    EXPECT_EQ(throughText(e, eventFromJson), e);
    const json j = toJson(s);
    EXPECT_EQ(j["playback"]["source"]["md5"], "0001abff000000000000000000000000");
    EXPECT_EQ(j["playback"]["plan"]["dsd"], "dop");
    EXPECT_EQ(j["playback"]["output"]["type"], "24in32");
    EXPECT_EQ(j["playback"]["error"], "deviceLost");
    EXPECT_EQ(j["playback"]["format"], "dsd");
    EXPECT_EQ(j["playback"]["md5"], "verified");
    EXPECT_EQ(j["playback"]["skipped"]["code"], "formatNotSupported");
    EXPECT_EQ(j["playback"]["decoder"], "symphonia");
    EXPECT_EQ(j["playback"]["activeDecoder"], "symphonia");
    EXPECT_TRUE(toJson(Snapshot{})["playback"]["activeDecoder"].is_null());
    EXPECT_EQ(j["settings"]["closeAction"], "exit");
    EXPECT_EQ(throughText(CommandStamp{1, 2, 3}, commandStampFromJson), (CommandStamp{1, 2, 3}));
}

// A stereo pair's speakers come back with its device: the JSON form loses nothing.
TEST(ApiJson, ADevicesSpeakersSurviveTheRoundTrip) {
    Snapshot s = fullSnapshot();
    s.devices.airplay = {{"PAIR", "HomePod pair", "", {"A1B2C3", "D4E5F6"}}};
    EXPECT_EQ(throughText(s, snapshotFromJson).devices.airplay, s.devices.airplay);
}

// A network player's maker and model come back with it too.
TEST(ApiJson, ADevicesModelSurvivesTheRoundTrip) {
    Snapshot s = fullSnapshot();
    s.devices.network = {{"uuid:player", "Living room", "", {}, "Denon DMP-A6"}};
    EXPECT_EQ(throughText(s, snapshotFromJson).devices.network, s.devices.network);
}

TEST(ApiJson, CoreAudioDevicesAndSettingsSurviveTheRoundTrip) {
    Snapshot s = fullSnapshot();
    s.devices.coreaudio = {{"BuiltInSpeakerDevice", "MacBook Speakers"}};
    s.devices.defaultCoreAudio = "BuiltInSpeakerDevice";
    s.settings.backend = Backend::CoreAudio;
    s.settings.coreaudio.shared = true;
    s.settings.coreaudio.fixedRate = 96000;
    EXPECT_EQ(throughText(s, snapshotFromJson), s);
    json j = toJson(s);
    j["devices"].erase("coreaudio");
    j["devices"].erase("defaultCoreAudio");
    const auto older = snapshotFromJson(j);
    EXPECT_TRUE(older.devices.coreaudio.empty());
    EXPECT_TRUE(older.devices.defaultCoreAudio.empty());
}

TEST(ApiJson, LiveLocalServerSnapshotSurvivesTheRoundTrip) {
    LocalServer server(Settings{}, std::filesystem::path{});
    server.waitIdle();
    const Snapshot s = server.snapshot();
    EXPECT_EQ(throughText(s, snapshotFromJson), s);
}

TEST(ApiJson, RootRemovalRoundTripsAndRequiresAnIntegerRootId) {
    Command c;
    c.kind = CommandKind::RemoveLibraryRoot;
    c.rootId = 42;
    EXPECT_EQ(throughText(c, commandFromJson), c);
    auto j = toJson(c);
    j.erase("rootId");
    EXPECT_THROW(commandFromJson(j), std::invalid_argument);
    j["rootId"] = 1.5;
    EXPECT_THROW(commandFromJson(j), std::invalid_argument);
    c.kind = CommandKind::Stop;
    c.rootId = 0;
    j = toJson(c);
    j.erase("rootId");
    EXPECT_EQ(commandFromJson(j), c);
}

TEST(ApiJson, PlayStatisticsResetRoundTripsTrackKeys) {
    Command c;
    c.kind = CommandKind::ResetPlayStatistics;
    c.tracks = {{7}, {8}};
    EXPECT_EQ(throughText(c, commandFromJson), c);
    auto j = toJson(c);
    j.erase("tracks");
    EXPECT_THROW(commandFromJson(j), std::invalid_argument);
    j["tracks"] = json::array({{{"track", 7}}});
    EXPECT_THROW(commandFromJson(j), std::invalid_argument);
    Command all;
    all.kind = CommandKind::ResetAllPlayStatistics;
    EXPECT_EQ(throughText(all, commandFromJson), all);
    j = toJson(all);
    j.erase("tracks");
    EXPECT_EQ(commandFromJson(j), all);
}

TEST(ApiJson, FavoriteCommandsRoundTrip) {
    Command track;
    track.kind = CommandKind::SetFavorite;
    track.tracks = {{7}};
    track.favorite = true;
    EXPECT_EQ(throughText(track, commandFromJson), track);
    auto j = toJson(track);
    j.erase("tracks");
    EXPECT_THROW(commandFromJson(j), std::invalid_argument);
    Command album;
    album.kind = CommandKind::SetAlbumFavorite;
    album.albums = {3, 5};
    album.favorite = true;
    EXPECT_EQ(throughText(album, commandFromJson), album);
    j = toJson(album);
    j["albums"] = json::array({"3"});
    EXPECT_THROW(commandFromJson(j), std::invalid_argument);
    Command level;
    level.kind = CommandKind::SetPlayerVolume;
    level.playerVolume = 48;
    EXPECT_EQ(throughText(level, commandFromJson), level);
    Command mute;
    mute.kind = CommandKind::SetPlayerMute;
    mute.playerMute = true;
    EXPECT_EQ(throughText(mute, commandFromJson), mute);
    Command artist;
    artist.kind = CommandKind::SetArtistFavorite;
    artist.artists = {{LibraryGroupField::Artist, "mizuki"}, {LibraryGroupField::Composer, "澤野弘之"}};
    artist.favorite = true;
    EXPECT_EQ(throughText(artist, commandFromJson), artist);
    j = toJson(artist);
    j["artists"][0]["field"] = "genre";
    EXPECT_THROW(commandFromJson(j), std::invalid_argument);
    j.erase("artists");
    EXPECT_THROW(commandFromJson(j), std::invalid_argument);
}

TEST(ApiJson, AddingALibraryRootRoundTripsItsPath) {
    Command c;
    c.kind = CommandKind::AddLibraryRoot;
    c.path = "\\\\nas\\音樂";
    EXPECT_EQ(throughText(c, commandFromJson), c);
    auto j = toJson(c);
    j.erase("path");
    EXPECT_THROW(commandFromJson(j), std::invalid_argument);
}

TEST(ApiJson, GroupingZonesRoundTripsTheZones) {
    Command c;
    c.kind = CommandKind::GroupZones;
    c.zone = "airplay:A1";
    c.zones = {"airplay:B2", "airplay:C3"};
    EXPECT_EQ(throughText(c, commandFromJson), c);
    auto j = toJson(c);
    j["zones"] = json::array({1});
    EXPECT_THROW(commandFromJson(j), std::invalid_argument);
}

// A wrong type or a number too large for its field is refused with std::invalid_argument, as every malformed value is,
// not let through cut to fit or thrown as nlohmann's own error.
TEST(ApiJson, AWrongTypeOrRangeIsRefusedAsMalformed) {
    json snapshot = toJson(fullSnapshot());
    snapshot["playback"]["plan"]["gainDb"] = "x";
    EXPECT_THROW(snapshotFromJson(snapshot), std::invalid_argument);
    snapshot = toJson(fullSnapshot());
    snapshot["playback"]["playerVolume"] = 4294967396ULL;
    EXPECT_THROW(snapshotFromJson(snapshot), std::invalid_argument);
    snapshot = toJson(fullSnapshot());
    snapshot["playback"]["source"]["sampleRate"] = 4294967296ULL + 44100;
    EXPECT_THROW(snapshotFromJson(snapshot), std::invalid_argument);
    json command = toJson(fullCommand());
    command["playerVolume"] = 4294967396ULL;
    EXPECT_THROW(commandFromJson(command), std::invalid_argument);
}

TEST(ApiJson, MalformedInputIsRefused) {
    json j = toJson(fullCommand());
    for (const char* key : {"kind", "frame", "sources", "repeat"}) {
        json missing = j;
        missing.erase(key);
        EXPECT_THROW(commandFromJson(missing), std::invalid_argument) << key;
    }
    json bad = j;
    bad["kind"] = "rewind";
    EXPECT_THROW(commandFromJson(bad), std::invalid_argument);
    bad = j;
    bad["frame"] = -1;
    EXPECT_THROW(commandFromJson(bad), std::invalid_argument);
    bad = j;
    bad["shuffle"] = "yes";
    EXPECT_THROW(commandFromJson(bad), std::invalid_argument);
    json snapshot = toJson(fullSnapshot());
    snapshot["playback"]["source"]["md5"] = "xyz";
    EXPECT_THROW(snapshotFromJson(snapshot), std::invalid_argument);
    EXPECT_THROW(snapshotFromJson(json::array()), std::invalid_argument);
}

TEST(ApiJson, ACommandAndAZoneWithoutASleepTimerAreRead) {
    json command = toJson(fullCommand());
    command.erase("sleep");
    EXPECT_FALSE(commandFromJson(command).sleep);
    Snapshot s = fullSnapshot();
    s.zones.emplace_back().id = "wasapi:";
    json snapshot = toJson(s);
    ASSERT_EQ(snapshot["zones"].size(), 1u);
    snapshot["zones"][0].erase("sleep");
    const auto read = snapshotFromJson(snapshot);
    ASSERT_EQ(read.zones.size(), 1u);
    EXPECT_FALSE(read.zones[0].sleep);
}
