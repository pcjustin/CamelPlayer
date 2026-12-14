// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// CoreAudio on the owner's Mac (docs/Task-breakdown.md MAC-R07): the Chord DAVE (32-bit integer, 32 to 768 kHz, DoP)
// and the built-in output (Float32, 44.1 to 96 kHz), each case a quiet tone (-30 dBFS) for about a second. What the
// device was given is read back from CoreAudio while it plays: the format the IOProc writes, the nominal rate and hog
// mode. Unplugging is not automated.
//
// Opt in with --gtest_also_run_disabled_tests --gtest_filter=*CoreAudioHardware*, with the display awake (macOS calls
// no IOProc while the display sleeps; `caffeinate -u -d` keeps it on).
#if defined(__APPLE__)
#include <gtest/gtest.h>

#include <CoreAudio/CoreAudio.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <thread>

#include "DsdFixture.h"
#include "Engine/PlaybackEngine.h"
#include "OutputBridge/CoreAudioOutput.h"
#include "TestUtil.h"

using namespace camel;
using namespace camel::audio;
using namespace std::chrono_literals;

namespace {

std::string findDevice(bool dave) {
    for (const auto& d : listCoreAudioDevices())
        if (dave ? d.name.find("Dave") != std::string::npos : d.id.starts_with("BuiltIn")) return d.id;
    return {};
}

struct Seen {
    AudioStreamBasicDescription virtualFormat{};
    double nominalRate = 0;
    pid_t hogOwner = -1;
};

// What CoreAudio reports for the device now.
Seen seen(const std::string& uid) {
    const auto at = [](AudioObjectPropertySelector s, AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
        return AudioObjectPropertyAddress{s, scope, kAudioObjectPropertyElementMain};
    };
    AudioObjectID device = kAudioObjectUnknown;
    CFStringRef cf = CFStringCreateWithCString(nullptr, uid.c_str(), kCFStringEncodingUTF8);
    UInt32 size = sizeof device;
    auto a = at(kAudioHardwarePropertyTranslateUIDToDevice);
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, sizeof cf, &cf, &size, &device);
    CFRelease(cf);
    Seen out;
    size = sizeof out.nominalRate;
    a = at(kAudioDevicePropertyNominalSampleRate);
    AudioObjectGetPropertyData(device, &a, 0, nullptr, &size, &out.nominalRate);
    size = sizeof out.hogOwner;
    a = at(kAudioDevicePropertyHogMode);
    AudioObjectGetPropertyData(device, &a, 0, nullptr, &size, &out.hogOwner);
    AudioStreamID stream = kAudioObjectUnknown;
    size = sizeof stream;
    a = at(kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput);
    AudioObjectGetPropertyData(device, &a, 0, nullptr, &size, &stream);
    size = sizeof out.virtualFormat;
    a = at(kAudioStreamPropertyVirtualFormat);
    AudioObjectGetPropertyData(stream, &a, 0, nullptr, &size, &out.virtualFormat);
    return out;
}

std::filesystem::path tone(uint32_t rate, uint32_t bits, double seconds = 1.5) {
    return testutil::generatedFile(
        {"coreaudio-" + std::to_string(bits) + "-" + std::to_string(rate) + "-" + std::to_string(int(seconds * 10)), rate, bits,
         2, seconds, true, -30});
}

std::filesystem::path dsdTone(uint32_t dsdRate) {
    const auto path = testutil::tempDir() / ("coreaudio-dsd" + std::to_string(dsdRate / 44100) + ".dsf");
    if (!std::filesystem::exists(path))
        dsdfixture::writeFile(path, dsdfixture::dsf(dsdfixture::dsdSine(dsdRate, 440, 0.0316, dsdRate / 8), {.rate = dsdRate}));
    return path;
}

Settings settingsFor(const std::string& uid) {
    Settings s;
    s.backend = Backend::CoreAudio;
    s.coreaudio.deviceId = uid;
    return s;
}

// Plays for `duration`; the position advances without errors or underruns.
EngineSnapshot playFor(PlaybackEngine& engine, std::chrono::milliseconds duration = 800ms) {
    engine.waitIdle();
    const auto start = engine.snapshot();
    EXPECT_FALSE(start.error) << start.errorDetail;
    EXPECT_EQ(start.state, PlayState::Playing);
    std::this_thread::sleep_for(duration);
    const auto end = engine.snapshot();
    EXPECT_FALSE(end.error) << end.errorDetail;
    EXPECT_GT(end.position, start.position);
    EXPECT_EQ(end.underruns, 0u);
    return end;
}

bool integer32(const AudioStreamBasicDescription& f) {
    return (f.mFormatFlags & kAudioFormatFlagIsSignedInteger) && (f.mFormatFlags & kAudioFormatFlagIsNonMixable) &&
           f.mBitsPerChannel == 32;
}

bool float32(const AudioStreamBasicDescription& f) {
    return (f.mFormatFlags & kAudioFormatFlagIsFloat) && f.mBitsPerChannel == 32;
}

struct PcmCase {
    bool dave;
    uint32_t rate, bits;
};

std::vector<PcmCase> pcmCases() {
    std::vector<PcmCase> out;
    for (uint32_t bits : {16u, 24u}) {
        for (uint32_t rate : {44100u, 48000u, 88200u, 96000u, 176400u, 192000u, 352800u, 384000u})
            out.push_back({true, rate, bits});
        for (uint32_t rate : {44100u, 48000u, 88200u, 96000u}) out.push_back({false, rate, bits});
    }
    return out;
}

} // namespace

class CoreAudioHardwarePcm : public ::testing::TestWithParam<PcmCase> {};

// The DAVE takes every rate in a non-mixable 32-bit integer format, bit-perfect; the built-in output takes Float32, a
// lossless conversion of 16 and 24 bits.
TEST_P(CoreAudioHardwarePcm, DISABLED_PlaysAtTheSourceRate) {
    const auto [dave, rate, bits] = GetParam();
    const std::string uid = findDevice(dave);
    if (uid.empty()) GTEST_SKIP() << (dave ? "the DAVE is not connected" : "no built-in output");
    PlaybackEngine engine(settingsFor(uid));
    engine.openAndPlay(tone(rate, bits));
    engine.waitIdle();
    const auto snap = engine.snapshot();
    ASSERT_FALSE(snap.error) << snap.errorDetail;
    ASSERT_TRUE(snap.plan && snap.output);
    EXPECT_EQ(snap.output->sampleRate, rate);
    const Seen device = seen(uid);
    EXPECT_EQ(device.nominalRate, rate);
    EXPECT_EQ(device.hogOwner, getpid());
    EXPECT_EQ(snap.outputStatus.mode, "CoreAudio exclusive · hog");
    if (dave) {
        EXPECT_TRUE(snap.bitPerfect());
        EXPECT_EQ(snap.output->type, SampleType::Int24In32);
        EXPECT_TRUE(integer32(device.virtualFormat)) << snap.outputStatus.detail;
    } else {
        EXPECT_EQ(snap.plan->state, PipelineState::LosslessConversion);
        EXPECT_EQ(snap.output->type, SampleType::Float32);
        EXPECT_TRUE(float32(device.virtualFormat)) << snap.outputStatus.detail;
    }
    playFor(engine);
    engine.stop();
    engine.waitIdle();
    EXPECT_EQ(seen(uid).hogOwner, -1);
}

INSTANTIATE_TEST_SUITE_P(Mac, CoreAudioHardwarePcm, ::testing::ValuesIn(pcmCases()),
                         [](const ::testing::TestParamInfo<PcmCase>& info) {
                             return std::string(info.param.dave ? "Dave_" : "BuiltIn_") + std::to_string(info.param.bits) + "_" +
                                    std::to_string(info.param.rate);
                         });

class CoreAudioHardwareDop : public ::testing::TestWithParam<uint32_t> {};

TEST_P(CoreAudioHardwareDop, DISABLED_PlaysDopOnTheDave) {
    const uint32_t dsdRate = GetParam();
    const std::string uid = findDevice(true);
    if (uid.empty()) GTEST_SKIP() << "the DAVE is not connected";
    PlaybackEngine engine(settingsFor(uid));
    engine.openAndPlay(dsdTone(dsdRate));
    engine.waitIdle();
    const auto snap = engine.snapshot();
    ASSERT_FALSE(snap.error) << snap.errorDetail;
    ASSERT_TRUE(snap.plan && snap.output);
    EXPECT_EQ(snap.plan->dsd, DsdPath::Dop);
    EXPECT_TRUE(snap.bitPerfect());
    EXPECT_EQ(snap.output->sampleRate, dsdRate / 16);
    EXPECT_EQ(seen(uid).nominalRate, dsdRate / 16);
    EXPECT_TRUE(integer32(seen(uid).virtualFormat));
    playFor(engine);
    engine.stop();
    engine.waitIdle();
}

INSTANTIATE_TEST_SUITE_P(Mac, CoreAudioHardwareDop,
                         ::testing::Values(dsdfixture::kDsd64, 2 * dsdfixture::kDsd64, 4 * dsdfixture::kDsd64),
                         [](const ::testing::TestParamInfo<uint32_t>& info) {
                             return "Dsd" + std::to_string(info.param / 44100);
                         });

// 192 kHz is converted to a rate the built-in output takes, or refused when conversion is not allowed; DSD reaches it
// only as PCM.
TEST(CoreAudioHardware, DISABLED_TheBuiltInOutputConvertsByTheRule) {
    const std::string uid = findDevice(false);
    if (uid.empty()) GTEST_SKIP() << "no built-in output";
    Settings settings = settingsFor(uid);
    {
        PlaybackEngine engine(settings);
        engine.openAndPlay(tone(192000, 24));
        engine.waitIdle();
        const auto snap = engine.snapshot();
        ASSERT_FALSE(snap.error) << snap.errorDetail;
        EXPECT_EQ(snap.plan->state, PipelineState::Processed);
        EXPECT_TRUE(snap.plan->resample);
        EXPECT_LE(snap.output->sampleRate, 96000u);
        playFor(engine);
        engine.stop();
    }
    {
        settings.convertWhenUnsupported = false;
        PlaybackEngine engine(settings);
        engine.openAndPlay(tone(192000, 24));
        engine.waitIdle();
        const auto snap = engine.snapshot();
        EXPECT_EQ(snap.error, ErrorCode::FormatNotSupported);
        EXPECT_NE(snap.state, PlayState::Playing);
    }
    {
        settings.convertWhenUnsupported = true;
        settings.convertDsdWhenUnsupported = true;
        PlaybackEngine engine(settings);
        engine.openAndPlay(dsdTone(dsdfixture::kDsd64));
        engine.waitIdle();
        const auto snap = engine.snapshot();
        ASSERT_FALSE(snap.error) << snap.errorDetail;
        EXPECT_EQ(snap.plan->dsd, DsdPath::Pcm);
        EXPECT_EQ(snap.output->type, SampleType::Float32);
        playFor(engine);
        engine.stop();
    }
}

TEST(CoreAudioHardware, DISABLED_SharedPlaysTheBuiltInOutputsOwnRateThroughTheMixer) {
    const std::string uid = findDevice(false);
    if (uid.empty()) GTEST_SKIP() << "no built-in output";
    Settings settings = settingsFor(uid);
    settings.coreaudio.shared = true;
    PlaybackEngine engine(settings);
    engine.openAndPlay(tone(44100, 16));
    engine.waitIdle();
    const auto snap = engine.snapshot();
    ASSERT_FALSE(snap.error) << snap.errorDetail;
    EXPECT_TRUE(snap.plan->shared);
    EXPECT_EQ(snap.plan->state, PipelineState::Processed);
    EXPECT_EQ(snap.output->sampleRate, uint32_t(seen(uid).nominalRate));
    EXPECT_EQ(seen(uid).hogOwner, -1);
    EXPECT_EQ(snap.outputStatus.mode, "CoreAudio shared");
    playFor(engine);
    engine.stop();
}

TEST(CoreAudioHardware, DISABLED_GaplessSeekAndPauseOnTheDave) {
    const std::string uid = findDevice(true);
    if (uid.empty()) GTEST_SKIP() << "the DAVE is not connected";
    PlaybackEngine engine(settingsFor(uid));
    engine.openAndPlay(tone(96000, 24, 1.5));
    engine.waitIdle();
    ASSERT_TRUE(engine.queueNext(tone(96000, 24, 3)));
    const auto before = engine.snapshot().transitions;
    for (int i = 0; i < 40 && engine.snapshot().transitions == before; ++i) std::this_thread::sleep_for(100ms);
    auto snap = engine.snapshot();
    EXPECT_GT(snap.transitions, before);
    EXPECT_EQ(snap.underruns, 0u);
    EXPECT_FALSE(snap.error) << snap.errorDetail;

    engine.seek(96000 * 2);
    engine.waitIdle();
    snap = engine.snapshot();
    EXPECT_GE(snap.position, 96000u * 2);
    playFor(engine, 300ms);

    engine.pause();
    ASSERT_TRUE(engine.waitForState(PlayState::Paused, 2s));
    const auto paused = engine.snapshot().position;
    std::this_thread::sleep_for(300ms);
    EXPECT_EQ(engine.snapshot().position, paused);
    engine.play();
    EXPECT_GT(playFor(engine, 300ms).position, paused);
    engine.stop();
    engine.waitIdle();
}

// Hog mode is held while open and given back on close; a second exclusive open is refused rather than shared.
TEST(CoreAudioHardware, DISABLED_AHoggedDeviceIsRefused) {
    for (const bool dave : {true, false}) {
        const std::string uid = findDevice(dave);
        if (uid.empty()) continue;
        CoreAudioSettings s;
        s.deviceId = uid;
        auto first = createCoreAudioOutput(s), second = createCoreAudioOutput(s);
        const DeviceFormat format{44100, 2, dave ? SampleType::Int24In32 : SampleType::Float32};
        ASSERT_TRUE(first->supports(format));
        struct Silence final : IRenderSource {
            size_t render(uint8_t*, size_t) noexcept override { return 0; }
        } silence;
        first->open(format, &silence);
        EXPECT_EQ(seen(uid).hogOwner, getpid());
        try {
            second->open(format, &silence);
            ADD_FAILURE() << "opened twice";
        } catch (const Error& e) {
            EXPECT_EQ(e.code(), ErrorCode::DeviceInUse) << e.what();
        }
        EXPECT_EQ(seen(uid).hogOwner, getpid());
        first->close();
        EXPECT_EQ(seen(uid).hogOwner, -1);
    }
}

#endif
