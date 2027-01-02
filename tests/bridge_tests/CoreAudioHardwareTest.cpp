// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#if defined(__APPLE__)
#include <gtest/gtest.h>

#include <CoreAudio/CoreAudio.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include "Common/platform/Paths.h"
#include "DsdFixture.h"
#include "Engine/PlaybackEngine.h"
#include "OutputBridge/CoreAudioOutput.h"
#include "OutputBridge/DeviceWatcher.h"
#include "Server/Playback/LocalServer.h"
#include "Server/Playback/Outputs.h"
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

AudioObjectID deviceOf(const std::string& uid) {
    AudioObjectID device = kAudioObjectUnknown;
    CFStringRef cf = CFStringCreateWithCString(nullptr, uid.c_str(), kCFStringEncodingUTF8);
    UInt32 size = sizeof device;
    const AudioObjectPropertyAddress a{kAudioHardwarePropertyTranslateUIDToDevice, kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, sizeof(CFStringRef), static_cast<const void*>(&cf), &size, &device);
    CFRelease(cf);
    return device;
}

struct Seen {
    AudioStreamBasicDescription virtualFormat{};
    double nominalRate = 0;
    pid_t hogOwner = -1;
};

Seen seen(const std::string& uid) {
    const auto at = [](AudioObjectPropertySelector s, AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
        return AudioObjectPropertyAddress{s, scope, kAudioObjectPropertyElementMain};
    };
    const AudioObjectID device = deviceOf(uid);
    Seen out;
    UInt32 size = sizeof out.nominalRate;
    auto a = at(kAudioDevicePropertyNominalSampleRate);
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
    EXPECT_TRUE(snap.bitPerfect());
    if (dave) {
        EXPECT_EQ(snap.output->type, SampleType::Int24In32);
        EXPECT_TRUE(integer32(device.virtualFormat)) << snap.outputStatus.detail;
    } else {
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

    engine.seek(uint64_t{96000} * 2);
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

TEST(CoreAudioHardware, DISABLED_HoldingTheDefaultOutputDoesNotChangeIt) {
    const std::string uid = defaultCoreAudioDevice();
    if (uid.empty()) GTEST_SKIP() << "no default output";
    std::atomic<int> changes = 0;
    const auto watcher = watchDefaultRenderDevice([&] { ++changes; });
    struct Silence final : IRenderSource {
        size_t render(uint8_t*, size_t) noexcept override { return 0; }
    } silence;
    for (int i = 0; i < 3; ++i) {
        auto output = createCoreAudioOutput({});
        DeviceFormat format{44100, 2, SampleType::Float32};
        if (!output->supports(format)) format.type = SampleType::Int24In32;
        output->open(format, &silence);
        output->start();
        std::this_thread::sleep_for(300ms);
        EXPECT_EQ(defaultCoreAudioDevice(), uid);
        output->close();
        std::this_thread::sleep_for(300ms);
    }
    EXPECT_EQ(changes, 0);
}

namespace {

template <class F> bool eventually(F done, std::chrono::milliseconds limit = 5s) {
    for (const auto end = std::chrono::steady_clock::now() + limit; !done(); std::this_thread::sleep_for(10ms))
        if (std::chrono::steady_clock::now() >= end) return false;
    return true;
}

class KeptRate {
public:
    explicit KeptRate(std::string uid) : uid_(std::move(uid)), rate_(seen(uid_).nominalRate) {}
    ~KeptRate() { change(rate_); }
    KeptRate(const KeptRate&) = delete;
    KeptRate& operator=(const KeptRate&) = delete;
    bool change(double to) const {
        const AudioObjectPropertyAddress a{kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal,
                                           kAudioObjectPropertyElementMain};
        AudioObjectSetPropertyData(deviceOf(uid_), &a, 0, nullptr, sizeof to, &to);
        return eventually([&] { return seen(uid_).nominalRate == to; });
    }

private:
    std::string uid_;
    double rate_;
};

class SilentSource final : public IRenderSource {
public:
    size_t render(uint8_t*, size_t) noexcept override { return 0; }
};

class CoreAudioHardwareRate : public ::testing::TestWithParam<bool> {
protected:
    void SetUp() override {
        uid = findDevice(GetParam());
        if (uid.empty()) GTEST_SKIP() << (GetParam() ? "the DAVE is not connected" : "no built-in output");
        kept.emplace(uid);
        ASSERT_TRUE(kept->change(96000));
        before = seen(uid).virtualFormat;
    }
    void play(IOutput& output, uint32_t rate) {
        output.open({rate, 2, GetParam() ? SampleType::Int24In32 : SampleType::Float32}, &silence);
        output.start();
        EXPECT_EQ(seen(uid).nominalRate, rate);
    }
    std::unique_ptr<IOutput> output() const { return createCoreAudioOutput(settingsFor(uid).coreaudio); }

    SilentSource silence;
    std::string uid;
    std::optional<KeptRate> kept;
    AudioStreamBasicDescription before{};
};

} // namespace

TEST_P(CoreAudioHardwareRate, DISABLED_ComesBackOnceTheOutputIsGone) {
    auto playing = output();
    play(*playing, 44100);
    playing.reset();
    const Seen after = seen(uid);
    EXPECT_EQ(after.nominalRate, 96000);
    EXPECT_EQ(after.virtualFormat.mFormatFlags, before.mFormatFlags);
    EXPECT_EQ(after.virtualFormat.mBitsPerChannel, before.mBitsPerChannel);
    EXPECT_EQ(after.hogOwner, -1);
}

TEST_P(CoreAudioHardwareRate, DISABLED_ComesBackAfterAStopButNotBetweenTwoTracks) {
    auto playing = output();
    play(*playing, 44100);
    playing->close();
    std::this_thread::sleep_for(300ms);
    EXPECT_EQ(seen(uid).nominalRate, 44100);
    play(*playing, 48000);
    std::this_thread::sleep_for(1500ms);
    EXPECT_EQ(seen(uid).nominalRate, 48000);
    playing->close();
    EXPECT_TRUE(eventually([&] { return seen(uid).nominalRate == 96000; }));
}

TEST_P(CoreAudioHardwareRate, DISABLED_ComesBackWhenAnotherOutputPlaysOnTheDevice) {
    auto first = output(), second = output();
    play(*first, 44100);
    first->close();
    play(*second, 48000);
    first.reset();
    EXPECT_EQ(seen(uid).nominalRate, 48000);
    second.reset();
    EXPECT_EQ(seen(uid).nominalRate, 96000);
}

TEST_P(CoreAudioHardwareRate, DISABLED_ComesBackAfterATrackTheDeviceCannotPlay) {
    auto playing = output();
    play(*playing, 44100);
    playing->close();
    EXPECT_THROW(playing->open({12345, 2, SampleType::Float32}, &silence), Error);
    playing.reset();
    EXPECT_EQ(seen(uid).nominalRate, 96000);
}

TEST_P(CoreAudioHardwareRate, DISABLED_ChangedElsewhereAfterwardsIsLeftAlone) {
    auto playing = output();
    play(*playing, 44100);
    playing->close();
    ASSERT_TRUE(kept->change(48000));
    playing.reset();
    std::this_thread::sleep_for(1500ms);
    EXPECT_EQ(seen(uid).nominalRate, 48000);
}

INSTANTIATE_TEST_SUITE_P(Mac, CoreAudioHardwareRate, ::testing::Bool(),
                         [](const ::testing::TestParamInfo<bool>& info) { return std::string(info.param ? "Dave" : "BuiltIn"); });

namespace {

class KeptVolume {
public:
    explicit KeptVolume(const std::string& uid) : device_(deviceOf(uid)), level(scalar()), muted_(value<UInt32>(kMute)) {}
    ~KeptVolume() {
        set(kScalar, level);
        set(kMute, muted_);
    }
    KeptVolume(const KeptVolume&) = delete;
    KeptVolume& operator=(const KeptVolume&) = delete;
    Float32 scalar() const { return value<Float32>(kScalar); }
    void moveElsewhere(Float32 to) const { set(kScalar, to); }

private:
    static constexpr auto kScalar = kAudioDevicePropertyVolumeScalar, kMute = kAudioDevicePropertyMute;
    static AudioObjectPropertyAddress at(AudioObjectPropertySelector s) {
        return {s, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain};
    }
    template <class T> T value(AudioObjectPropertySelector s) const {
        T out{};
        UInt32 size = sizeof out;
        const auto a = at(s);
        EXPECT_EQ(AudioObjectGetPropertyData(device_, &a, 0, nullptr, &size, &out), noErr);
        return out;
    }
    template <class T> void set(AudioObjectPropertySelector s, T to) const {
        const auto a = at(s);
        EXPECT_EQ(AudioObjectSetPropertyData(device_, &a, 0, nullptr, sizeof to, &to), noErr);
    }
    AudioObjectID device_;

public:
    const Float32 level;

private:
    UInt32 muted_;
};

} // namespace

TEST(CoreAudioHardware, DISABLED_ADevicesOwnVolumeIsReadFollowedAndSet) {
    for (const bool dave : {true, false}) {
        const std::string uid = findDevice(dave);
        if (uid.empty()) continue;
        SCOPED_TRACE(uid);
        const KeptVolume kept(uid);
        if (kept.level < 0.05f) GTEST_SKIP() << "the device is turned down too far to lower it";
        const auto volume = openCoreAudioVolume(uid);
        ASSERT_TRUE(volume);
        ASSERT_TRUE(volume->current());
        EXPECT_EQ(volume->current()->level, uint32_t(std::lround(kept.level * 100)));
        EXPECT_TRUE(volume->current()->db);
        EXPECT_EQ(kept.scalar(), kept.level) << "reading it changed it";

        const auto lower = uint32_t(kept.level * 50);
        volume->setLevel(lower);
        EXPECT_TRUE(eventually([&] { return volume->current() && volume->current()->level <= lower + 1; }));
        EXPECT_NEAR(kept.scalar(), lower / 100.0f, 0.02f);
        kept.moveElsewhere(kept.level);
        EXPECT_TRUE(eventually([&] { return std::cmp_equal(volume->current()->level, std::lround(kept.level * 100)); }));

        const bool muted = volume->current()->muted;
        volume->setMuted(!muted);
        EXPECT_TRUE(eventually([&] { return volume->current()->muted != muted; }));
    }
    EXPECT_FALSE(openCoreAudioVolume("no such device"));
}

TEST(CoreAudioHardware, DISABLED_TwoDevicesPlayAtOnceEachHeldByItsZone) {
    const std::string dave = findDevice(true), builtIn = findDevice(false);
    if (dave.empty() || builtIn.empty()) GTEST_SKIP() << "needs the DAVE and the built-in output";
    const KeptVolume kept(builtIn);
    Settings settings = settingsFor({});
    settings.autoplay = false;
    for (const auto& uid : {dave, builtIn}) {
        SavedOutput output;
        output.backend = Backend::CoreAudio;
        output.id = output.coreaudio.deviceId = uid;
        output.name = uid;
        output.enabled = true;
        output.zone.autoplay = false;
        if (uid == builtIn) output.volumeMode = VolumeMode::Player;
        settings.outputs.push_back(output);
    }
    server::LocalServer server(fromJson(toJson(settings)));
    const auto playback = [&](const std::string& uid) {
        for (const auto& zone : server.snapshot().zones)
            if (zone.id == server::zoneId(Backend::CoreAudio, uid)) return zone.playback;
        ADD_FAILURE() << "no zone for " << uid;
        return server::PlaybackSnapshot{};
    };
    const auto play = [&](const std::string& uid, const std::filesystem::path& file) {
        server::Command c;
        c.kind = server::CommandKind::QueueReplace;
        c.zone = server::zoneId(Backend::CoreAudio, uid);
        c.sources.emplace_back(utf8Of(file));
        server.submit(std::move(c));
        server.waitIdle();
    };
    const auto playing = [&](const std::string& uid) {
        const auto p = playback(uid);
        return p.state == server::PlaybackState::Playing && p.position > 0;
    };
    play(dave, tone(96000, 24, 8));
    play(builtIn, tone(44100, 16, 8));
    ASSERT_TRUE(eventually([&] { return playing(dave) && playing(builtIn); }, 15s))
        << playback(dave).errorDetail << " / " << playback(builtIn).errorDetail;

    EXPECT_EQ(seen(dave).hogOwner, getpid());
    EXPECT_EQ(seen(builtIn).hogOwner, getpid());
    EXPECT_EQ(seen(dave).nominalRate, 96000);
    EXPECT_EQ(seen(builtIn).nominalRate, 44100);
    EXPECT_FALSE(playback(dave).playerVolume) << "a fixed volume is left alone";
    EXPECT_TRUE(eventually([&] { return playback(builtIn).playerVolume == uint32_t(std::lround(kept.level * 100)); }));
    if (defaultCoreAudioDevice() == builtIn) {
        play("", tone(48000, 16));
        EXPECT_NE(playback("").state, server::PlaybackState::Playing);
        EXPECT_TRUE(eventually([&] { return playback("").error == ErrorCode::DeviceInUse; })) << playback("").errorDetail;
    }
    server::Command lower;
    lower.kind = server::CommandKind::SetPlayerVolume;
    lower.zone = server::zoneId(Backend::CoreAudio, builtIn);
    lower.playerVolume = uint32_t(kept.level * 50);
    server.submit(std::move(lower));
    EXPECT_TRUE(eventually([&] { return kept.scalar() < kept.level; }));

    const auto d = playback(dave).position, b = playback(builtIn).position;
    std::this_thread::sleep_for(2s);
    for (const auto& [uid, before] : {std::pair{dave, d}, std::pair{builtIn, b}}) {
        const auto p = playback(uid);
        EXPECT_GT(p.position, before);
        EXPECT_EQ(p.underruns, 0u);
        EXPECT_TRUE(p.bitPerfect());
    }
    server.shutdown();
    EXPECT_EQ(seen(dave).hogOwner, -1);
    EXPECT_EQ(seen(builtIn).hogOwner, -1);
}

#endif
