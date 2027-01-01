// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <numbers>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "Engine/PlaybackEngine.h"
#include "TestUtil.h"

using namespace camel;
using namespace camel::audio;
using namespace std::chrono_literals;

namespace {
struct Route {
    Backend backend;
    const char* device;
};

const Route routes[] = {{Backend::Wasapi, "Chord"},
                        {Backend::Asio, "Chord"},
                        {Backend::Ks, "Chord"},
                        {Backend::Wasapi, "Cirrus"},
                        {Backend::Ks, "Cirrus"}};

bool selectDevice(Settings& settings, Backend backend, const char* name) {
    const auto devices = backend == Backend::Wasapi ? listWasapiDevices()
                         : backend == Backend::Asio ? listAsioDrivers()
                                                    : listKsPins();
    const auto it = std::find_if(devices.begin(), devices.end(), [&](const DeviceEntry& device) {
        return device.name.find(name) != std::string::npos && device.name.find("unavailable") == std::string::npos;
    });
    if (it == devices.end()) return false;
    settings.backend = backend;
    if (backend == Backend::Wasapi)
        settings.wasapi.deviceId = it->id;
    else if (backend == Backend::Asio)
        settings.asio.driverClsid = it->id;
    else
        settings.ks.deviceId = it->id;
    return true;
}

// When playback does not advance, a 3 s timeline shows whether it starts late or stays stuck.
std::string stallTrace(PlaybackEngine& engine) {
    std::string trace;
    for (int i = 0; i < 30; i++) {
        std::this_thread::sleep_for(100ms);
        const auto s = engine.snapshot();
        trace += " " + std::to_string(s.position) + (s.error ? "!" : "") + "/u" + std::to_string(s.underruns);
    }
    const auto s = engine.snapshot();
    return "positions every 100 ms:" + trace + "; " + s.outputStatus.mode + ", " + s.outputStatus.detail + ", buffer " +
           std::to_string(s.outputStatus.bufferFrames) + (s.error ? ", error " + s.errorDetail : "");
}

void expectPlaying(PlaybackEngine& engine, Backend backend, const char* phase) {
    SCOPED_TRACE(phase);
    engine.waitIdle();
    auto snap = engine.snapshot();
    ASSERT_FALSE(snap.error) << snap.errorDetail;
    ASSERT_EQ(snap.state, PlayState::Playing);
    ASSERT_TRUE(snap.output);
    ASSERT_TRUE(snap.source);
    EXPECT_EQ(snap.backend, backend);
    EXPECT_EQ(snap.output->sampleRate, snap.source->sampleRate);
    EXPECT_TRUE(snap.bitPerfect());
    const auto position = snap.position;
    std::this_thread::sleep_for(350ms);
    snap = engine.snapshot();
    EXPECT_FALSE(snap.error) << snap.errorDetail;
    EXPECT_GT(snap.position, position) << stallTrace(engine);
    EXPECT_EQ(snap.underruns, 0u);
}

// Milliseconds until `done` holds, polled every millisecond; -1 after 5 s.
template <class Done> double msUntil(Done done) {
    const auto start = std::chrono::steady_clock::now();
    while (!done()) {
        if (std::chrono::steady_clock::now() - start > 5s) return -1;
        std::this_thread::sleep_for(1ms);
    }
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

double median(std::vector<double> times) {
    std::ranges::sort(times);
    return times[times.size() / 2];
}

std::string listed(const std::vector<double>& times) {
    std::string text;
    for (const double t : times) text += (text.empty() ? "" : ", ") + std::to_string(std::lround(t));
    return "median " + std::to_string(std::lround(median(times))) + " ms (" + text + ")";
}
} // namespace

class HardwarePlayback : public ::testing::TestWithParam<int> {};

std::string hardwareCaseName(const ::testing::TestParamInfo<HardwarePlayback::ParamType>& info) {
    const auto& route = routes[info.param];
    return std::string(route.device) + "_" + backendId(route.backend);
}

// Opt in with --gtest_also_run_disabled_tests --gtest_filter=M0_21/*.
TEST_P(HardwarePlayback, DISABLED_PlayPauseSeekStopAndSwitch) {
    const auto route = routes[GetParam()];
    Settings settings;
    ASSERT_TRUE(selectDevice(settings, route.backend, route.device));
    const auto file = testutil::tempDir().parent_path().parent_path() / "testdata" / "Sample_BeeMoved_96kHz24bit.flac";
    ASSERT_TRUE(std::filesystem::exists(file));
    RecordProperty("device", route.device);
    RecordProperty("backend", backendName(route.backend));
    PlaybackEngine engine(settings);
    engine.openAndPlay(file);
    ASSERT_NO_FATAL_FAILURE(expectPlaying(engine, settings.backend, "start"));
    engine.pause();
    engine.waitIdle();
    ASSERT_EQ(engine.snapshot().state, PlayState::Paused);
    std::this_thread::sleep_for(150ms);
    const auto pausedPosition = engine.snapshot().position;
    std::this_thread::sleep_for(150ms);
    EXPECT_EQ(engine.snapshot().position, pausedPosition);
    engine.play();
    ASSERT_NO_FATAL_FAILURE(expectPlaying(engine, settings.backend, "resume"));
    const uint64_t target = 10ull * engine.snapshot().source->sampleRate;
    engine.seek(target);
    engine.waitIdle();
    ASSERT_NO_FATAL_FAILURE(expectPlaying(engine, settings.backend, "seek"));
    EXPECT_GE(engine.snapshot().position, target);
    EXPECT_LT(engine.snapshot().position, target + 2ull * engine.snapshot().source->sampleRate);
    for (const auto nextRoute : routes) {
        if (std::string(nextRoute.device) != route.device || nextRoute.backend == route.backend) continue;
        ASSERT_TRUE(selectDevice(settings, nextRoute.backend, route.device));
        const auto before = engine.snapshot().position;
        engine.applySettings(settings);
        ASSERT_NO_FATAL_FAILURE(expectPlaying(engine, settings.backend, "backend switch"));
        EXPECT_GE(engine.snapshot().position, before);
    }
    engine.stop();
    engine.waitIdle();
    EXPECT_EQ(engine.snapshot().state, PlayState::Stopped);
    EXPECT_EQ(engine.snapshot().position, 0u);
    EXPECT_FALSE(engine.snapshot().output);
    engine.play();
    ASSERT_NO_FATAL_FAILURE(expectPlaying(engine, settings.backend, "replay"));
    engine.stop();
    engine.waitIdle();
}

namespace {
// From the request until the new position is heard, the next track is heard, or the engine is paused, on the Chord over
// ASIO, for two files in one format of 30 s each. Played from CAMEL_ASIO_RESPONSE_DIR (a share, say) when it is set,
// where the times are only reported, as they are the network's too.
void measureResponse(std::filesystem::path first, std::filesystem::path second, uint32_t rate) {
    Settings settings;
    ASSERT_TRUE(selectDevice(settings, Backend::Asio, "Chord"));
    wchar_t dir[MAX_PATH];
    const DWORD length = GetEnvironmentVariableW(L"CAMEL_ASIO_RESPONSE_DIR", dir, DWORD(std::size(dir)));
    const bool local = !length || length >= std::size(dir);
    if (!local) {
        for (auto* file : {&first, &second}) {
            const auto copy = std::filesystem::path(dir) / file->filename();
            std::filesystem::copy_file(*file, copy, std::filesystem::copy_options::overwrite_existing);
            *file = copy;
        }
    }
    PlaybackEngine engine(settings);
    std::vector<double> seeks, changes, pauses, plays;
    for (int round = 0; round < 5; ++round) {
        const auto& file = round % 2 ? second : first;
        engine.openAndPlay(file);
        ASSERT_TRUE(engine.waitForState(PlayState::Playing, 5s)) << engine.snapshot().errorDetail;
        std::this_thread::sleep_for(1s);

        const uint64_t target = uint64_t(10 + round) * rate;
        engine.seek(target);
        seeks.push_back(msUntil([&] {
            const auto s = engine.snapshot();
            return s.state == PlayState::Playing && s.position > target;
        }));
        std::this_thread::sleep_for(1s);

        const auto& next = round % 2 ? first : second;
        engine.openAndPlay(next);
        changes.push_back(msUntil([&] {
            const auto s = engine.snapshot();
            return s.file == next && s.state == PlayState::Playing && s.position > 0 && s.position < 5ull * rate;
        }));
        std::this_thread::sleep_for(1s);

        engine.pause();
        pauses.push_back(msUntil([&] { return engine.snapshot().state == PlayState::Paused; }));
        std::this_thread::sleep_for(100ms);
        const uint64_t paused = engine.snapshot().position;
        std::this_thread::sleep_for(200ms);
        EXPECT_EQ(engine.snapshot().position, paused);
        engine.play();
        plays.push_back(msUntil([&] {
            const auto s = engine.snapshot();
            return s.state == PlayState::Playing && s.position > paused;
        }));
        std::this_thread::sleep_for(500ms);
        EXPECT_FALSE(engine.snapshot().error) << engine.snapshot().errorDetail;
        EXPECT_EQ(engine.snapshot().underruns, 0u);
    }
    const auto status = engine.snapshot().outputStatus;
    // Paused for longer, the device has stopped, and starts again at play.
    engine.pause();
    std::this_thread::sleep_for(3s);
    const uint64_t paused = engine.snapshot().position;
    engine.play();
    const double resumed = msUntil([&] {
        const auto s = engine.snapshot();
        return s.state == PlayState::Playing && s.position > paused;
    });
    EXPECT_GE(resumed, 0);
    EXPECT_LT(resumed, 500);
    engine.stop();
    engine.waitIdle();
    std::printf("%s, %s, buffer %u frames (%.1f ms)\n", status.mode.c_str(), status.detail.c_str(), status.bufferFrames,
                status.periodMs);
    std::printf("seek: %s\nchange: %s\npause: %s\nplay: %s\n", listed(seeks).c_str(), listed(changes).c_str(),
                listed(pauses).c_str(), listed(plays).c_str());
    if (!local) return;
    EXPECT_LT(median(seeks), 120);
    EXPECT_LT(median(changes), 120);
    EXPECT_LT(median(pauses), 50);
    EXPECT_LT(median(plays), 50);
}
} // namespace

// Opt in with --gtest_also_run_disabled_tests --gtest_filter=AsioResponseHardware.*. A -40 dB tone.
TEST(AsioResponseHardware, DISABLED_SeekChangeAndPauseOnTheChord) {
    constexpr uint32_t kRate = 44100;
    measureResponse(testutil::generatedFile({"asio-response-a", kRate, 16, 2, 30.0, true, -40.0}),
                    testutil::generatedFile({"asio-response-b", kRate, 16, 2, 30.0, true, -40.0}), kRate);
}

// A file read at over 1 MB/s, which a share measures before it plays: a -40 dB tone over noise in its 14 lowest bits
// (about -60 dB), so it does not compress.
TEST(AsioResponseHardware, DISABLED_SeekChangeAndPauseOnTheChordInHighResolution) {
    constexpr uint32_t kRate = 352800;
    std::vector<std::filesystem::path> files;
    for (const char* name : {"asio-response-hires-a.flac", "asio-response-hires-b.flac"}) {
        const auto path = testutil::tempDir() / name;
        if (!std::filesystem::exists(path)) {
            uint32_t noise = 7; // the same noise every time, from a linear congruential generator
            std::vector<int32_t> samples(size_t(kRate) * 30 * 2);
            for (size_t i = 0; i < samples.size(); ++i) {
                const size_t frame = i / 2;
                const double tone = 0.01 * std::sin(2 * std::numbers::pi * 440.0 * double(frame) / kRate);
                noise = noise * 1664525u + 1013904223u;
                samples[i] = int32_t(std::lround(tone * 8388607.0)) + int32_t((noise >> 8) & 0x3fff) - 0x2000;
            }
            camel::audio::testaudio::writeFlacSamples(path, samples, kRate, 24, 2);
        }
        files.push_back(path);
    }
    measureResponse(files[0], files[1], kRate);
}

INSTANTIATE_TEST_SUITE_P(M0_21, HardwarePlayback, ::testing::Values(0, 1, 2, 3, 4), hardwareCaseName);

namespace {

class SilenceHeldOnce final : public IRenderSource {
public:
    std::atomic<int64_t> holdMs{0};
    std::atomic<uint64_t> taken{0};

    size_t render(uint8_t*, size_t frames) noexcept override {
        if (const int64_t held = holdMs.exchange(0)) std::this_thread::sleep_for(std::chrono::milliseconds(held));
        taken += frames;
        return 0;
    }
};

struct HeldRoute {
    const char* name;
    const char* device;
    Backend backend;
    void (*choose)(Settings&);
};

void polled(Settings& s) {
    s.wasapi.eventDriven = false;
}
void shared(Settings& s) {
    s.wasapi.shared = true;
}
void sharedPolled(Settings& s) {
    shared(s);
    polled(s);
}

const std::array heldRoutes{
    HeldRoute{"CirrusExclusiveEvent", "Cirrus", Backend::Wasapi, [](Settings&) {}},
    HeldRoute{"CirrusExclusivePolling", "Cirrus", Backend::Wasapi, polled},
    HeldRoute{"CirrusSharedEvent", "Cirrus", Backend::Wasapi, shared},
    HeldRoute{"CirrusSharedPolling", "Cirrus", Backend::Wasapi, sharedPolled},
    HeldRoute{"CirrusWaveRtEvent", "Cirrus", Backend::Ks, [](Settings& s) { s.ks.mode = KsMode::WaveRtEvent; }},
    HeldRoute{"CirrusWaveRtPolling", "Cirrus", Backend::Ks, [](Settings& s) { s.ks.mode = KsMode::WaveRtPoll; }},
    HeldRoute{"ChordExclusiveEvent", "Chord", Backend::Wasapi, [](Settings&) {}},
    HeldRoute{"ChordExclusivePolling", "Chord", Backend::Wasapi, polled},
    HeldRoute{"ChordSharedEvent", "Chord", Backend::Wasapi, shared},
    HeldRoute{"ChordSharedPolling", "Chord", Backend::Wasapi, sharedPolled},
    HeldRoute{"ChordStandard", "Chord", Backend::Ks, [](Settings& s) { s.ks.mode = KsMode::Standard; }},
};

std::optional<DeviceFormat> takenBy(IOutput& output) {
    for (const uint32_t rate : {44100U, 48000U})
        for (const SampleType type : {SampleType::Int16, SampleType::Int32, SampleType::Float32})
            if (const DeviceFormat format{.sampleRate = rate, .channels = 2, .type = type}; output.supports(format))
                return format;
    return std::nullopt;
}

} // namespace

class HeldOutputHardware : public ::testing::TestWithParam<HeldRoute> {};

TEST_P(HeldOutputHardware, DISABLED_CountsTheTimeTheDeviceHadNothing) {
    Settings settings;
    if (!selectDevice(settings, GetParam().backend, GetParam().device)) GTEST_SKIP() << GetParam().device << " is not connected";
    GetParam().choose(settings);
    SilenceHeldOnce source;
    const auto output = createOutput(settings);
    const auto format = takenBy(*output);
    ASSERT_TRUE(format);
    output->open(*format, &source);
    output->start();
    std::this_thread::sleep_for(1500ms);
    const auto steady = output->status();
    EXPECT_EQ(steady.lateCallbacks, 0U) << steady.mode << ", " << steady.detail;

    source.holdMs = int64_t(150 + steady.bufferFrames * 1000.0 / format->sampleRate);
    std::this_thread::sleep_for(2500ms);
    const auto held = output->status();
    EXPECT_EQ(held.lateCallbacks, 1U) << held.mode << ", " << held.detail;
    EXPECT_GE(held.longestGapMs, 50) << "a driver may hold some of its own";
    EXPECT_LE(held.longestGapMs, 190);
    RecordProperty("longestGapMs", std::to_string(held.longestGapMs));

    output->pause();
    std::this_thread::sleep_for(500ms);
    output->start();
    std::this_thread::sleep_for(2500ms);
    EXPECT_EQ(output->status().lateCallbacks, 1U) << "a pause is no gap";
    output->close();
}

INSTANTIATE_TEST_SUITE_P(Routes, HeldOutputHardware, ::testing::ValuesIn(heldRoutes),
                         [](const ::testing::TestParamInfo<HeldRoute>& route) { return std::string(route.param.name); });

TEST(StalledOutputHardware, DISABLED_ThePolledChordPlaysOnAtItsPace) {
    Settings settings;
    if (!selectDevice(settings, Backend::Wasapi, "Chord")) GTEST_SKIP() << "the Chord is not connected";
    polled(settings);
    SilenceHeldOnce source;
    const auto output = createOutput(settings);
    const auto format = takenBy(*output);
    ASSERT_TRUE(format);
    output->open(*format, &source);
    output->start();
    std::this_thread::sleep_for(8s);
    source.holdMs = int64_t(150 + output->status().bufferFrames * 1000.0 / format->sampleRate);
    std::this_thread::sleep_for(2500ms);

    const auto from = std::chrono::steady_clock::now();
    const uint64_t takenBefore = source.taken;
    std::this_thread::sleep_for(3s);
    const double passedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
    const double playedMs = double(source.taken - takenBefore) * 1000.0 / format->sampleRate;
    RecordProperty("lostMs", std::to_string(passedMs - playedMs));
    EXPECT_NEAR(playedMs, passedMs, 50) << output->status().detail;
    output->close();
}
