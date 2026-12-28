// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Several Control points at once (docs/Plan.md §17.8): each follows a zone of its own, sees what the others do, and
// finds the Server again when it was lost.
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <thread>

#include "Common/platform/Paths.h"
#include "ControlPoint/DitherDepth.h"
#include "ControlPoint/GroupRows.h"
#include "ControlPoint/QueueUndo.h"
#include "ControlPoint/WindowClose.h"
#include "OutputBridge/CaptureOutput.h"
#include "Server/Playback/LocalServer.h"
#include "Server/Playback/Outputs.h"
#include "Server/Remote/ApiServer.h"
#include "Server/Remote/RemoteServer.h"
#include "TestUtil.h"

using namespace camel;
using namespace camel::server;
using namespace std::chrono_literals;

namespace {

std::string zone(size_t number) {
    return zoneId(Backend::Wasapi, "zone-" + std::to_string(number));
}

class ControlPointsTest : public ::testing::Test {
protected:
    std::filesystem::path dir;
    std::unique_ptr<LocalServer> local;
    std::unique_ptr<ApiServer> api;
    uint16_t port = 0;
    std::vector<std::unique_ptr<RemoteServer>> points;

    void SetUp() override {
        dir = testutil::tempDir() / "control-points" /
              (std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()) + "-" +
               std::to_string(camel::platform::processId()) + "-" +
               std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(dir);
        startServer();
        serve(0);
    }

    void TearDown() override {
        points.clear();
        api.reset();
        if (local) local->shutdown();
        local.reset();
    }

    void startServer() {
        Settings s;
        s.autoplay = false;
        s.wasapi.deviceId = "zone-1";
        for (size_t i = 1; i <= 2; ++i) {
            SavedOutput output;
            output.backend = Backend::Wasapi;
            output.id = output.wasapi.deviceId = "zone-" + std::to_string(i);
            output.name = "Zone " + std::to_string(i);
            output.enabled = true;
            output.zone.autoplay = false;
            s.outputs.push_back(output);
        }
        local = std::make_unique<LocalServer>(fromJson(toJson(s)), std::filesystem::path{}, [this](const Settings& settings) {
            audio::CaptureOptions options;
            options.file = dir / (settings.wasapi.deviceId + ".raw");
            options.accepts = [](const audio::DeviceFormat& f) { return f.type == audio::SampleType::Int32; };
            options.realtime = true;
            return audio::createCaptureOutput(options);
        });
        local->waitIdle();
    }

    void serve(uint16_t at, const std::string& version = CAMEL_VERSION_STRING) {
        ApiServer::Options options;
        options.port = at;
        options.portsToTry = 1;
        options.loopbackOnly = true;
        options.serverId = "test-server";
        options.serverName = "Test PC";
        options.appVersion = version;
        options.pairings = dir / "pairings.json";
        api = std::make_unique<ApiServer>(*local, options);
        port = api->port();
    }

    // The next Control point, "Control <n>", paired with a code after the first; it keeps its own settings.
    RemoteServer& connect() {
        const auto name = "Control " + std::to_string(points.size() + 1);
        const auto paired = RemoteServer::pair("127.0.0.1", port, name, points.empty() ? "" : api->pairingCode());
        RemoteServer::Options options;
        options.host = "127.0.0.1";
        options.port = port;
        options.cache = dir / "cache";
        options.token = paired.token;
        options.ownSettings = dir / (name + ".json");
        points.push_back(std::make_unique<RemoteServer>(options));
        return *points.back();
    }

    void play(IServer& server, size_t number) {
        Command c;
        c.kind = CommandKind::QueueReplace;
        c.zone = zone(number);
        c.sources.emplace_back(utf8Of(testutil::testFile("16-44.1k")));
        c.sources.emplace_back(utf8Of(testutil::testFile("16-44.1k")));
        server.submit(c);
        server.waitIdle();
    }

    static bool within(const std::function<bool()>& done, std::chrono::milliseconds time = 10s) {
        const auto deadline = std::chrono::steady_clock::now() + time * testutil::kSlowdown;
        while (std::chrono::steady_clock::now() < deadline) {
            if (done()) return true;
            std::this_thread::sleep_for(20ms);
        }
        return done();
    }

    static const ZoneSnapshot& of(const Snapshot& s, size_t number) {
        const auto found = std::ranges::find(s.zones, zone(number), &ZoneSnapshot::id);
        if (found == s.zones.end()) throw std::runtime_error("no zone " + zone(number));
        return *found;
    }

    static PlaybackState state(const IServer& server, size_t number) { return of(server.snapshot(), number).playback.state; }
};

} // namespace

// Ten Control points see every zone change, each following its own zone: the first zone before any played, and for one
// new to the Server, the zone playing.
TEST_F(ControlPointsTest, TenControlPointsSeeEveryZoneAndANewOneFollowsTheZonePlaying) {
    for (int i = 0; i < 10; ++i) connect();
    for (const auto& point : points) EXPECT_EQ(point->snapshot().selectedZone, zone(1));
    play(*local, 2);
    for (const auto& point : points)
        EXPECT_TRUE(within([&] { return state(*point, 2) == PlaybackState::Playing; })) << "every Control point sees it";
    auto& late = connect();
    EXPECT_EQ(late.snapshot().selectedZone, zone(2));
    EXPECT_EQ(late.snapshot().playback.state, PlaybackState::Playing) << "the zone followed is the one shown";
    EXPECT_EQ(points.front()->snapshot().selectedZone, zone(1)) << "the others keep theirs";
}

// A zone chosen on a Control point is followed there alone: the Server's own output in use stays, and the Control
// point's commands go to its zone.
TEST_F(ControlPointsTest, AControlPointFollowsTheZoneItChoosesAndCommandsGoThere) {
    auto& point = connect();
    auto settings = nativeSettings(point.snapshot().settings);
    selectOutput(settings, Backend::Wasapi, "zone-2", point.snapshot().devices);
    Command choose;
    choose.kind = CommandKind::ApplySettings;
    choose.settings = settingsDto(settings);
    point.submit(choose);
    point.waitIdle();
    EXPECT_EQ(point.snapshot().selectedZone, zone(2));
    EXPECT_EQ(local->snapshot().selectedZone, zone(1));
    EXPECT_EQ(local->snapshot().settings.wasapi.deviceId, "zone-1");

    play(*local, 1);
    play(*local, 2);
    Command pause;
    pause.kind = CommandKind::Pause;
    point.submit(pause);
    point.waitIdle();
    EXPECT_TRUE(within([&] { return state(*local, 2) == PlaybackState::Paused; }));
    EXPECT_EQ(state(*local, 1), PlaybackState::Playing);
    const auto change = of(local->snapshot(), 2).change;
    EXPECT_EQ(change.kind, "paused");
    EXPECT_EQ(change.name, "Control 1");
    EXPECT_EQ(change.device, point.device());
    EXPECT_TRUE(within([&] { return of(point.snapshot(), 2).change.name == "Control 1"; }));

    EXPECT_TRUE(within([&] {
        const auto devices = api->pairedDevices();
        return devices.size() == 1 && devices[0]["connected"] == true && devices[0]["zone"] == zone(2);
    })) << "the paired devices list shows the zone it follows";
}

// Transfer to… takes every Control point that followed the queue to its new zone, the one that moved it included.
TEST_F(ControlPointsTest, ATransferTakesTheControlPointsFollowingTheQueueAlong) {
    auto& mover = connect();
    auto& other = connect();
    play(*local, 1);
    Command transfer;
    transfer.kind = CommandKind::Transfer;
    transfer.target = zone(2);
    mover.submit(transfer);
    mover.waitIdle();
    for (auto* point : {&mover, &other}) EXPECT_TRUE(within([&] { return point->snapshot().selectedZone == zone(2); }));
    EXPECT_EQ(of(other.snapshot(), 1).change.kind, "transferred");
    const auto left = of(local->snapshot(), 1);
    EXPECT_EQ(left.playback.state, PlaybackState::Stopped);
    EXPECT_FALSE(left.track);
    EXPECT_EQ(left.playback.pathUtf8, "");
    EXPECT_FALSE(left.playback.source);
    EXPECT_EQ(left.playback.total, 0U);
}

// Two Control points changing one setting at once: the last to arrive is kept, and both show it.
TEST_F(ControlPointsTest, ASettingChangedFromTwoKeepsTheLast) {
    auto& first = connect();
    auto& second = connect();
    for (auto [point, preset] : {std::pair{&first, "First"}, std::pair{&second, "Second"}}) {
        auto settings = point->snapshot().settings;
        settings.eq.enabled = true;
        settings.eq.preset = preset;
        Command command;
        command.kind = CommandKind::ApplySettings;
        command.settings = settings;
        point->submit(command);
    }
    local->waitIdle();
    const auto kept = local->snapshot().settings.eq.preset;
    EXPECT_EQ(kept, "Second");
    for (auto* point : {&first, &second}) EXPECT_TRUE(within([&] { return point->snapshot().settings.eq.preset == kept; }));
}

// Two Control points removing entries of one queue at once: each removes its own, by entry ID.
TEST_F(ControlPointsTest, TwoControlPointsEditingOneQueueEachKeepTheirChange) {
    auto& first = connect();
    auto& second = connect();
    Command fill;
    fill.kind = CommandKind::QueueAdd;
    fill.zone = zone(1);
    for (int i = 0; i < 4; ++i) fill.sources.emplace_back(utf8Of(testutil::testFile("16-44.1k")));
    local->submit(fill);
    local->waitIdle();
    const auto entries = local->snapshot().queue.entries;
    ASSERT_EQ(entries.size(), 4U);
    std::thread a([&] {
        Command remove;
        remove.kind = CommandKind::QueueRemove;
        remove.entryIds = {entries[1].id};
        first.submit(remove);
    });
    std::thread b([&] {
        Command remove;
        remove.kind = CommandKind::QueueRemove;
        remove.entryIds = {entries[2].id};
        second.submit(remove);
    });
    a.join();
    b.join();
    local->waitIdle();
    const auto left = of(local->snapshot(), 1).queue.entries;
    ASSERT_EQ(left.size(), 2U);
    EXPECT_EQ(left[0].id, entries[0].id);
    EXPECT_EQ(left[1].id, entries[3].id);
}

// A Server gone and back: the Control point says it is lost, then connects again by itself with the Server's state.
TEST_F(ControlPointsTest, AControlPointConnectsAgainOnceTheServerIsBack) {
    auto& point = connect();
    EXPECT_EQ(point.link(), IServer::Link::Connected);
    const auto version = point.serverVersion();
    EXPECT_NE(version, "");
    const auto at = port;
    api.reset();
    EXPECT_TRUE(within([&] { return point.link() == IServer::Link::Lost; }));
    EXPECT_EQ(point.serverVersion(), "") << "the one that answers next may be another";
    EXPECT_THROW(point.libraryRoots(), std::runtime_error);
    play(*local, 2);
    serve(at);
    EXPECT_TRUE(within([&] { return point.link() == IServer::Link::Connected; }, 15s));
    EXPECT_TRUE(within([&] { return point.serverVersion() == version; }));
    EXPECT_TRUE(within([&] { return state(point, 2) == PlaybackState::Playing; }));
    EXPECT_TRUE(within([&] {
        const auto devices = api->pairedDevices();
        return devices.size() == 1 && devices[0]["zone"] == point.snapshot().selectedZone;
    })) << "the Server it connected to again knows the zone it follows";
}

// A Server started again counts its revisions and commands from the start: the window's cursor, which took the first
// Server's, takes the new one's snapshots too.
TEST_F(ControlPointsTest, AWindowFollowsAServerStartedAgain) {
    auto& point = connect();
    SnapshotCursor cursor;
    for (int i = 0; i < 5; ++i) {
        play(point, 1);
        Command stop;
        stop.kind = CommandKind::Stop;
        cursor.expect(point.submit(stop));
        point.waitIdle();
    }
    ASSERT_TRUE(cursor.accept(point.snapshot()));
    const auto at = port;
    api.reset();
    local->shutdown();
    startServer();
    serve(at);
    EXPECT_TRUE(within([&] { return point.link() == IServer::Link::Connected; }, 15s));
    play(*local, 2);
    EXPECT_TRUE(within([&] {
        cursor.accept(point.snapshot());
        return cursor.current() && of(*cursor.current(), 2).playback.state == PlaybackState::Playing;
    })) << "the window shows what the Server started again plays";
}

TEST_F(ControlPointsTest, AServerBackInANewerReleaseIsNoLongerControlled) {
    auto& point = connect();
    const auto at = port;
    api.reset();
    EXPECT_TRUE(within([&] { return point.link() == IServer::Link::Lost; }));
    serve(at, "99.0.0");
    EXPECT_TRUE(within([&] { return point.link() == IServer::Link::ThisTooOld; }, 15s));
    EXPECT_EQ(point.serverVersion(), "99.0.0");
}

// A revoked Control point is told so rather than trying again.
TEST_F(ControlPointsTest, ARevokedControlPointStopsTrying) {
    auto& point = connect();
    api->revoke(point.device());
    EXPECT_TRUE(within([&] { return point.link() == IServer::Link::Refused; }, 15s));
}

// A Control point's new name may not be another paired device's.
TEST_F(ControlPointsTest, ARenameToATakenNameIsAskedToChange) {
    auto& first = connect();
    connect();
    const auto taken = first.renameDevice("Control 2");
    EXPECT_EQ(taken["error"], "nameTaken");
    EXPECT_EQ(taken["suggestion"], "Control 2 (2)");
    EXPECT_EQ(first.renameDevice("Study PC")["name"], "Study PC");
    const auto devices = api->pairedDevices();
    EXPECT_TRUE(std::ranges::any_of(devices, [](const nlohmann::json& d) { return d["name"] == "Study PC"; }));
    Command stop;
    stop.kind = CommandKind::Stop;
    play(*local, 1);
    first.submit(stop);
    first.waitIdle();
    EXPECT_EQ(of(local->snapshot(), 1).change.name, "Study PC") << "its later changes carry the new name";
}

// Closing a Control point's window leaves the Server's zones as they are; the Server's own window still pauses them as it
// goes (CR3-R03-01).
TEST_F(ControlPointsTest, ClosingAControlPointsWindowLeavesTheServersZonesPlaying) {
    auto& point = connect();
    Command c;
    c.kind = CommandKind::QueueReplace;
    c.zone = zone(1);
    c.sources.emplace_back(utf8Of(testutil::generatedFile({"close-window-20s", 44100, 16, 2, 20.0})));
    point.submit(c);
    point.waitIdle();
    ASSERT_TRUE(within([&] { return state(*local, 1) == PlaybackState::Playing; }));
    if (auto command = ui::commandOnClose(point.filesHere())) {
        point.submit(*command);
        point.waitIdle();
    }
    local->waitIdle();
    EXPECT_EQ(state(*local, 1), PlaybackState::Playing);
    const auto own = ui::commandOnClose(local->filesHere());
    ASSERT_TRUE(own);
    EXPECT_EQ(own->kind, CommandKind::PauseAll);
}

// Undo after clearing a paused queue brings it back as it was, once each and in its order, its paused entry where it
// was, as a playing one does (CR3-R03-02).
TEST_F(ControlPointsTest, UndoingAClearBringsTheQueueBackAsItWas) {
    auto& point = connect();
    Command c;
    c.kind = CommandKind::QueueReplace;
    c.zone = zone(1);
    for (int i = 1; i <= 3; ++i)
        c.sources.emplace_back(utf8Of(testutil::generatedFile({"queue-undo-" + std::to_string(i), 44100, 16, 2, 20.0})));
    c.index = 1;
    point.submit(c);
    point.waitIdle();
    ASSERT_TRUE(
        within([&] { return state(*local, 1) == PlaybackState::Playing && of(local->snapshot(), 1).playback.position > 4410; }));
    Command pause;
    pause.kind = CommandKind::Pause;
    pause.zone = zone(1);
    point.submit(pause);
    point.waitIdle();
    ASSERT_TRUE(within([&] { return state(*local, 1) == PlaybackState::Paused; }));
    ASSERT_TRUE(within([&] { return point.snapshot().playback.state == PlaybackState::Paused; }));
    const auto before = of(local->snapshot(), 1);
    const auto cleared = ui::clearedQueue(point.snapshot());
    ASSERT_EQ(cleared.zone, zone(1));
    Command clear;
    clear.kind = CommandKind::QueueClear;
    clear.zone = zone(1);
    point.submit(clear);
    point.waitIdle();
    for (const auto& command : ui::undoCommands(cleared)) point.submit(command);
    point.waitIdle();
    if (auto reorder = ui::undoReorder(cleared, point.snapshot())) {
        point.submit(*reorder);
        point.waitIdle();
    }
    local->waitIdle();
    const auto after = of(local->snapshot(), 1);
    std::vector<std::string> was, is;
    for (const auto& e : before.queue.entries) was.push_back(e.source.pathUtf8());
    for (const auto& e : after.queue.entries) is.push_back(e.source.pathUtf8());
    EXPECT_EQ(is, was);
    ASSERT_EQ(after.queue.entries.size(), 3U);
    EXPECT_EQ(after.queueEntryId, after.queue.entries[1].id) << "the paused entry is the second again";
    EXPECT_EQ(after.playback.state, PlaybackState::Paused);
    EXPECT_NEAR(double(after.playback.position), double(before.playback.position), 4410.0);
}

TEST_F(ControlPointsTest, UndoingAClearKeepsTheMarksOfAutoplay) {
    auto& point = connect();
    const auto file = [](int i) {
        return TrackSource(utf8Of(testutil::generatedFile({"queue-marks-" + std::to_string(i), 44100, 16, 2, 20.0})));
    };
    const auto submit = [&](Command c) {
        c.zone = zone(1);
        point.submit(c);
        point.waitIdle();
    };
    const auto marks = [&] {
        local->waitIdle();
        std::vector<bool> out;
        const auto snapshot = local->snapshot();
        for (const auto& e : of(snapshot, 1).queue.entries) out.push_back(e.automatic);
        return out;
    };
    Command c;
    c.kind = CommandKind::QueueReplace;
    c.sources = {file(1), file(2)};
    c.index = 1;
    submit(c);
    c = {};
    c.kind = CommandKind::Pause;
    submit(c);
    c = {};
    c.kind = CommandKind::QueueAdd;
    c.sources = {file(3), file(4)};
    c.automatic = {1};
    submit(c);
    ASSERT_EQ(marks(), (std::vector{false, false, false, true}));
    ASSERT_TRUE(within([&] { return point.snapshot().queue.entries.size() == 4; }));
    const auto cleared = ui::clearedQueue(point.snapshot());
    c = {};
    c.kind = CommandKind::QueueClear;
    submit(c);
    ASSERT_EQ(marks(), std::vector{false});
    for (const auto& command : ui::undoCommands(cleared)) submit(command);
    if (auto reorder = ui::undoReorder(cleared, point.snapshot())) submit(*reorder);
    EXPECT_EQ(marks(), (std::vector{false, false, false, true}));

    c = {};
    c.kind = CommandKind::QueueAdd;
    c.sources = {file(5)};
    submit(c);
    EXPECT_EQ(marks(), (std::vector{false, false, false, false})) << "the user's track takes the place of autoplay's";
    EXPECT_EQ(of(local->snapshot(), 1).queue.entries.back().source, file(5));
}

namespace {

// The DAVE through WASAPI, Kernel Streaming and its ASIO driver, and the Cirrus, as the Server lists them.
Snapshot daveAndCirrus() {
    Snapshot s;
    s.devices.wasapi = {{"w-dave", "Digital Output (Chord Async USB 44.1kHz-768kHz)"}, {"w-cirrus", "Speakers (Cirrus Logic)"}};
    s.devices.wasapi[0].container = "{C-DAVE}";
    s.devices.wasapi[1].container = "{C-CIRRUS}";
    s.devices.ks = {{"k-dave", "Chord Async USB 44.1kHz-768kHz / Chord Electronics Ltd. Streaming [Standard]"}};
    s.devices.ks[0].container = "{C-DAVE}";
    s.devices.asio = {{"a-dave", "ASIO Chord  1.05"}};
    const auto zoneOf = [](Backend backend, const char* id, const char* name) {
        ZoneSnapshot z;
        z.backend = backend;
        z.output = id;
        z.id = zoneId(backend, id);
        z.name = name;
        return z;
    };
    s.zones = {zoneOf(Backend::Wasapi, "w-dave", "DAVE"), zoneOf(Backend::Ks, "k-dave", "DAVE KS"),
               zoneOf(Backend::Asio, "a-dave", "DAVE ASIO"), zoneOf(Backend::Wasapi, "w-cirrus", "Cirrus")};
    return s;
}

std::vector<camel::server::OutputRow> rowsOf(const Snapshot& s) {
    std::vector<camel::server::OutputRow> rows;
    for (const auto& z : s.zones) {
        camel::server::OutputRow row;
        row.backend = z.backend;
        row.id = z.output;
        row.name = z.name;
        row.enabled = true;
        rows.push_back(row);
    }
    return rows;
}

const ui::GroupRow& rowFor(const std::vector<ui::GroupRow>& rows, const std::string& zone) {
    const auto found = std::ranges::find(rows, zone, &ui::GroupRow::zone);
    if (found == rows.end()) throw std::runtime_error("no row " + zone);
    return *found;
}

} // namespace

// The group dialog of a zone greys the other ways to its own device, an ASIO driver among them both ways round
// (OP-R119, CR3-R03-03).
TEST(GroupRowsTest, AnotherWayToTheZonesOwnDeviceIsGreyedItsAsioDriverIncluded) {
    const auto s = daveAndCirrus();
    const auto rows = rowsOf(s);
    const auto asio = ui::groupRows(s, rows, s.zones[2]);
    for (const char* other : {"wasapi:w-dave", "ks:k-dave"}) {
        EXPECT_TRUE(rowFor(asio, other).same) << other;
        EXPECT_FALSE(rowFor(asio, other).enabled) << other;
    }
    EXPECT_FALSE(rowFor(asio, "wasapi:w-cirrus").same);
    EXPECT_TRUE(rowFor(asio, "wasapi:w-cirrus").enabled);
    const auto wasapi = ui::groupRows(s, rows, s.zones[0]);
    EXPECT_TRUE(rowFor(wasapi, "asio:a-dave").same);
    EXPECT_TRUE(rowFor(wasapi, "ks:k-dave").same);
}

// A device another zone holds paused is greyed as in use by it, as one a zone plays on is (CR3-R03-04).
TEST(GroupRowsTest, ADeviceAnotherZoneHoldsPausedIsInUse) {
    auto s = daveAndCirrus();
    s.zones[1].playback.state = PlaybackState::Paused;
    s.zones[0].inUseBy = s.zones[1].id;
    s.zones[2].inUseBy = s.zones[1].id;
    const auto rows = ui::groupRows(s, rowsOf(s), s.zones[3]);
    EXPECT_EQ(rowFor(rows, "wasapi:w-dave").heldBy, "DAVE KS");
    EXPECT_FALSE(rowFor(rows, "wasapi:w-dave").enabled);
    EXPECT_EQ(rowFor(rows, "ks:k-dave").heldBy, "") << "the zone holding it may join";
    EXPECT_TRUE(rowFor(rows, "ks:k-dave").enabled);
}

// The signal path names the depth the engine dithers to: a 16-bit source resampled for the Chord DAVE through ASIO
// (32-bit) is dithered at 24 bits, not at its own 16.
TEST(SignalPath, ADitheredTrackShowsTheDepthTheEngineQuantizesTo) {
    using camel::audio::SampleType;
    EXPECT_EQ(ui::ditheredBits(16, SampleType::Int32), 24u);
    EXPECT_EQ(ui::ditheredBits(16, SampleType::Int24), 24u);
    EXPECT_EQ(ui::ditheredBits(16, SampleType::Int24In32), 24u);
    EXPECT_EQ(ui::ditheredBits(24, SampleType::Int16), 16u);
    EXPECT_EQ(ui::ditheredBits(32, SampleType::Int32), 32u);
    EXPECT_EQ(ui::ditheredBits(16, SampleType::Int16), 16u);
}
