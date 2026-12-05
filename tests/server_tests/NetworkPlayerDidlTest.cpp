// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// OP-R127 on the owner's network players: each still plays when the DIDL-Lite names the format sent, as sent and as
// converted. Quiet tones only, a few seconds each; run by hand with CAMEL_DIDL_PLAYER set to part of a player's name.
#include <gtest/gtest.h>

#include <algorithm>
#include <iostream>
#include <thread>

#include "Common/util/Text.h"
#include "DsdFixture.h"
#include "Server/Playback/LocalServer.h"
#include "TestUtil.h"

using namespace camel;
using namespace camel::server;
using namespace std::chrono_literals;

namespace {

const ZoneSnapshot& in(const Snapshot& s, const std::string& id) {
    const auto found = std::ranges::find(s.zones, id, &ZoneSnapshot::id);
    if (found == s.zones.end()) throw std::runtime_error("no zone " + id);
    return *found;
}

double seconds(const ZoneSnapshot& z) {
    return z.playback.source ? double(z.playback.position) / z.playback.source->sampleRate : 0.0;
}

std::filesystem::path quietDsd(uint32_t rate) {
    const auto file = testutil::tempDir() / ("didl-dsd" + std::to_string(rate / 44100) + ".dsf");
    if (std::filesystem::exists(file)) return file;
    const auto raw = dsdfixture::dsdSine(rate, 440, 0.0032, size_t(double(rate) / 8 * 20));
    dsdfixture::DsfSpec spec;
    spec.rate = rate;
    dsdfixture::writeFile(file, dsdfixture::dsf(raw, spec));
    return file;
}

} // namespace

TEST(NetworkPlayerDidl, DISABLED_APlayerPlaysWithTheFormatInItsDidl) {
    wchar_t part[64] = {};
    GetEnvironmentVariableW(L"CAMEL_DIDL_PLAYER", part, 64);
    const std::string name = toUtf8(part);
    if (name.empty()) GTEST_SKIP() << "set CAMEL_DIDL_PLAYER to part of a player's name";
    Settings settings;
    settings.autoplay = false;
    std::string udn;
    {
        LocalServer scout(fromJson(toJson(settings)));
        const auto deadline = std::chrono::steady_clock::now() + 60s;
        while (udn.empty() && std::chrono::steady_clock::now() < deadline) {
            Command refresh;
            refresh.kind = CommandKind::RefreshDevices;
            scout.submit(refresh);
            scout.waitIdle();
            for (const auto& d : scout.snapshot().devices.network)
                if (d.name.find(name) != std::string::npos) udn = d.id;
            if (udn.empty()) std::this_thread::sleep_for(2s);
        }
        scout.shutdown();
    }
    ASSERT_FALSE(udn.empty()) << "no network player named " << name;
    SavedOutput output;
    output.backend = Backend::Network;
    output.id = output.network.udn = udn;
    output.enabled = true;
    output.zone.autoplay = false;
    output.volumeMode = VolumeMode::Player;
    settings.outputs = {output};
    settings.convertWhenUnsupported = settings.convertDsdWhenUnsupported = true;
    const std::string zone = zoneId(Backend::Network, udn);
    LocalServer server(fromJson(toJson(settings)));
    // The Server that plays finds the player itself before it can play to it.
    const auto found = std::chrono::steady_clock::now() + 60s;
    const auto listed = [&] {
        const auto devices = server.snapshot().devices.network;
        return std::ranges::any_of(devices, [&](const DeviceInfo& d) { return d.id == udn; });
    };
    while (!listed() && std::chrono::steady_clock::now() < found) {
        Command refresh;
        refresh.kind = CommandKind::RefreshDevices;
        server.submit(refresh);
        server.waitIdle();
        if (!listed()) std::this_thread::sleep_for(2s);
    }
    ASSERT_TRUE(listed()) << "the playing Server did not find " << name;
    for (const auto& file : {testutil::generatedFile({"didl-16-44", 44100, 16, 2, 20.0, true, -50.0}),
                             testutil::generatedFile({"didl-24-96", 96000, 24, 2, 20.0, true, -50.0}), quietDsd(2822400)}) {
        Command play;
        play.kind = CommandKind::QueueReplace;
        play.zone = zone;
        play.sources.emplace_back(toUtf8(file.wstring()));
        server.submit(play);
        server.waitIdle();
        const auto deadline = std::chrono::steady_clock::now() + 40s;
        while (std::chrono::steady_clock::now() < deadline && seconds(in(server.snapshot(), zone)) < 3.0)
            std::this_thread::sleep_for(200ms);
        const auto s = in(server.snapshot(), zone);
        const auto& out = s.playback.output;
        std::cout << file.filename().string() << ": " << (seconds(s) >= 3.0 ? "played" : "did not play") << ", sent "
                  << (out ? std::to_string(out->sampleRate) + " Hz, type " + std::to_string(int(out->type)) : "nothing")
                  << (s.playback.error ? ", error " + s.playback.errorDetail : "") << '\n'
                  << std::flush;
        EXPECT_GE(seconds(s), 3.0) << file.filename().string();
        Command stop;
        stop.kind = CommandKind::Stop;
        stop.zone = zone;
        server.submit(stop);
        server.waitIdle();
        std::this_thread::sleep_for(2s);
    }
    server.shutdown();
}
