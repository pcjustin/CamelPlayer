// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Raw DSD playback (docs/Plan.md §5.3, §5.8): DSF read by DSD Nexus reaches a simulated device as native DSD or DoP,
// bit for bit, with format-correct silence and continuous DoP markers; carrier rates are never assumed.
#include <gtest/gtest.h>

#include <bit>
#include <cmath>
#include <fstream>
#include <functional>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

#include "DsdFixture.h"
#include "Engine/FormatRule.h"
#include "Engine/PlaybackEngine.h"
#include "Engine/SamplePacker.h"
#include "OutputBridge/CaptureOutput.h"
#include "StartedSnapshot.h"
#include "TestUtil.h"

using namespace camel;
using namespace camel::audio;
using namespace dsdfixture;

namespace {

constexpr uint32_t kDsd64Frames = kDsd64 / 8; // byte frames per second

struct Played {
    EngineSnapshot snapshot;
    std::optional<OutputPlan> plan;
    std::string bytes;
};

// 0.3 s of DSD64. The capture runs at the device's pace: the Engine prepares device bytes only DSP_LEAD_MS ahead, so
// a capture pulling as fast as it can would meet underruns, which a raw DSD stream fills with the idle pattern.
std::filesystem::path dsfFile(const std::string& name, const Bytes& raw, uint32_t channels = 2, uint32_t rate = kDsd64) {
    const auto path = testutil::tempDir() / ("dsd-play-" + name + ".dsf");
    writeFile(path, dsf(raw, {.channels = channels, .rate = rate}));
    return path;
}

Played play(const std::filesystem::path& file, const Settings& settings, std::function<bool(const DeviceFormat&)> accepts,
            uint64_t startFrame = 0) {
    const auto out = testutil::tempDir() / "dsd-play-capture.raw";
    std::filesystem::remove(out);
    CaptureOptions options;
    options.file = out;
    options.accepts = std::move(accepts);
    options.realtime = true;
    Played played;
    {
        PlaybackEngine engine(settings, [&](const Settings&) { return createCaptureOutput(options); });
        testutil::StartedSnapshot started(engine);
        engine.load(file);
        if (startFrame) engine.seek(startFrame);
        engine.play();
        engine.waitIdle();
        played.plan = started.get().value_or(engine.snapshot()).plan;
        EXPECT_TRUE(engine.waitForState(PlayState::Stopped, std::chrono::seconds(30)));
        played.snapshot = engine.snapshot();
    }
    std::ifstream in(out, std::ios::binary);
    played.bytes.assign(std::istreambuf_iterator<char>(in), {});
    return played;
}

// DoP frames carry raw byte frames pairwise from `start` (the last pair completed with idle pattern), then idle
// pattern; markers alternate across every captured frame.
void expectDop(const Played& played, const Bytes& raw, size_t start = 0) {
    ASSERT_TRUE(played.plan);
    const size_t bps = bytesPerSample(played.plan->format.type);
    const size_t frames = played.bytes.size() / (2 * bps);
    const size_t total = raw.size() / 2;
    const size_t audio = (total - start + 1) / 2;
    ASSERT_GE(frames, audio);
    const auto byte = [&](size_t frame, size_t channel, size_t offset) {
        return uint8_t(played.bytes[(frame * 2 + channel) * bps + offset]);
    };
    for (size_t f = 0; f < frames; f++)
        for (size_t c = 0; c < 2; c++) {
            const uint8_t marker = byte(f, c, bps - 1);
            ASSERT_TRUE(marker == 0x05 || marker == 0xFA) << "frame " << f;
            if (f) ASSERT_NE(marker, byte(f - 1, c, bps - 1)) << "markers repeat at frame " << f;
            if (bps == 4) ASSERT_EQ(byte(f, c, 0), 0) << "frame " << f;
            const size_t first = start + 2 * f, second = first + 1;
            const uint8_t expectFirst = f < audio ? raw[first * 2 + c] : 0x69;
            const uint8_t expectSecond = f < audio && second < total ? raw[second * 2 + c] : 0x69;
            ASSERT_EQ(byte(f, c, bps - 2), expectFirst) << "frame " << f << " channel " << c;
            ASSERT_EQ(byte(f, c, bps - 3), expectSecond) << "frame " << f << " channel " << c;
        }
}

bool dopDevice(const DeviceFormat& f, SampleType type, uint32_t maxRate = 768000) {
    return f.type == type && f.sampleRate <= maxRate;
}

} // namespace

TEST(DsdPlayback, NegotiatesNativeThenDopAndNeverPcm) {
    const SourceInfo dsd64{kDsd64Frames, 2, 1, 1000};
    const auto native = negotiateDsd(dsd64, true, std::nullopt, [](const DeviceFormat&) { return true; });
    ASSERT_TRUE(native);
    EXPECT_EQ(native->dsd, DsdPath::Native);
    EXPECT_EQ(native->format, (DeviceFormat{kDsd64Frames, 2, SampleType::Dsd8}));
    EXPECT_EQ(native->state, PipelineState::BitPerfect);

    const auto noNative = [](const DeviceFormat& f) { return f.type != SampleType::Dsd8; };
    const auto dop = negotiateDsd(dsd64, true, std::nullopt, noNative);
    ASSERT_TRUE(dop);
    EXPECT_EQ(dop->dsd, DsdPath::Dop);
    EXPECT_EQ(dop->format, (DeviceFormat{176400, 2, SampleType::Int24}));
    EXPECT_EQ(negotiateDsd(dsd64, false, SampleType::Int24In32, noNative)->format.type, SampleType::Int24In32);
    EXPECT_FALSE(negotiateDsd(dsd64, false, SampleType::Int16, noNative));
    EXPECT_FALSE(negotiateDsd(dsd64, true, std::nullopt, [](const DeviceFormat& f) {
        return f.type == SampleType::Int16 || f.type == SampleType::Float32;
    }));

    const auto mono = negotiateDsd({kDsd64Frames, 1, 1, 1000}, false, std::nullopt, noNative);
    ASSERT_TRUE(mono);
    EXPECT_TRUE(mono->duplicate);
    EXPECT_FALSE(negotiateDsd({kDsd64Frames, 6, 1, 1000}, false, std::nullopt, noNative));
    EXPECT_FALSE(negotiateDsd({44100, 2, 16, 1000}, false, std::nullopt, noNative));
}

TEST(DsdPlayback, CarrierRatesComeFromTheDeviceNotAssumptions) {
    const auto upTo768k = [](const DeviceFormat& f) { return dopDevice(f, SampleType::Int24In32); };
    const auto dsd256 = negotiateDsd({4 * kDsd64Frames, 2, 1, 1000}, false, std::nullopt, upTo768k);
    ASSERT_TRUE(dsd256);
    EXPECT_EQ(dsd256->format.sampleRate, 705600u);
    // DSD512 DoP needs a 1411.2 kHz carrier: refused on a 768 kHz device, used only where the device reports it.
    EXPECT_FALSE(negotiateDsd({8 * kDsd64Frames, 2, 1, 1000}, false, std::nullopt, upTo768k));
    const auto dsd512 = negotiateDsd({8 * kDsd64Frames, 2, 1, 1000}, false, std::nullopt,
                                     [](const DeviceFormat& f) { return dopDevice(f, SampleType::Int24In32, 1411200); });
    ASSERT_TRUE(dsd512);
    EXPECT_EQ(dsd512->format.sampleRate, 1411200u);
}

TEST(DsdPlayback, DopCarriesRawDsdWithContinuousMarkersInEveryContainer) {
    const Bytes raw = rawDsd(size_t(kDsd64Frames * 3 / 10) + 1, 2, 21); // odd: the last DoP frame is padded
    const auto file = dsfFile("dop", raw);
    for (const auto type : {SampleType::Int24, SampleType::Int24In32, SampleType::Int32}) {
        const auto played = play(file, Settings{}, [type](const DeviceFormat& f) { return dopDevice(f, type); });
        ASSERT_FALSE(played.snapshot.error) << played.snapshot.errorDetail;
        ASSERT_TRUE(played.plan);
        EXPECT_EQ(played.plan->dsd, DsdPath::Dop);
        EXPECT_EQ(played.plan->format, (DeviceFormat{176400, 2, type}));
        EXPECT_EQ(played.plan->state, PipelineState::BitPerfect);
        EXPECT_EQ(played.snapshot.decoder, defaultDecoder(AudioFormat::Dsd));
        expectDop(played, raw);
    }
    Settings camel;
    camel.decoderByFormat[AudioFormat::Dsd] = DecoderKind::Camel;
    const auto played = play(file, camel, [](const DeviceFormat& f) { return dopDevice(f, SampleType::Int24); });
    EXPECT_EQ(played.snapshot.decoder, DecoderKind::Camel);
    expectDop(played, raw);
}

// Raw DSD bypasses every PCM node (docs/Plan.md §5.9), even nodes that would change PCM.
TEST(DsdPlayback, RawDsdPassesActingDspNodesBy) {
    const Bytes raw = rawDsd(size_t(kDsd64Frames * 3 / 10), 2, 23);
    Settings settings;
    settings.eq.enabled = true;
    settings.eq.bands.front().gainDb = 9.0;
    settings.crossfeed.enabled = true;
    settings.volume = {VolumeMode::Software, -20.0, false};
    settings.crossfade = {true, 3.0};
    const auto played =
        play(dsfFile("dsp-bypass", raw), settings, [](const DeviceFormat& f) { return dopDevice(f, SampleType::Int24); });
    ASSERT_FALSE(played.snapshot.error) << played.snapshot.errorDetail;
    ASSERT_TRUE(played.plan);
    EXPECT_EQ(played.plan->dsd, DsdPath::Dop);
    EXPECT_EQ(played.plan->state, PipelineState::BitPerfect);
    EXPECT_TRUE(played.plan->dsp.empty());
    EXPECT_EQ(played.plan->volumeDb, 0.0);
    EXPECT_EQ(played.plan->crossfadeSeconds, 0.0);
    EXPECT_EQ(played.plan->fadeSkip, FadeSkip::RawDsd);
    expectDop(played, raw);
}

TEST(DsdPlayback, NativeDsdIsTheRawStreamFollowedByIdlePattern) {
    const Bytes raw = rawDsd(size_t(kDsd64Frames * 3 / 10), 2, 22);
    Settings settings;
    settings.backend = Backend::Asio;
    ASSERT_EQ(settings.asio.dsdOutput, DsdOutput::Native);
    const auto played = play(dsfFile("native", raw), settings, [](const DeviceFormat& f) { return f.type == SampleType::Dsd8; });
    ASSERT_FALSE(played.snapshot.error) << played.snapshot.errorDetail;
    ASSERT_TRUE(played.plan);
    EXPECT_EQ(played.plan->dsd, DsdPath::Native);
    ASSERT_GE(played.bytes.size(), raw.size());
    EXPECT_TRUE(std::equal(raw.begin(), raw.end(), reinterpret_cast<const uint8_t*>(played.bytes.data())));
    EXPECT_TRUE(std::all_of(played.bytes.begin() + ptrdiff_t(raw.size()), played.bytes.end(), [](char b) { return b == 0x69; }));
}

// A stream another device fetches takes only what was rendered: idle pattern filling a paused or not yet resumed Engine
// would be played as silence in the middle of the track, and counted by the player but not by the Engine (heard as a
// jump back of the position on HQPlayer, 2026-11-17).
TEST(DsdPlayback, AStreamedOutputGetsNoIdlePatternWhilePaused) {
    struct Probe {
        IRenderSource* source = nullptr;
        DeviceFormat format;
    } probe;
    class StreamOutput final : public IOutput {
    public:
        explicit StreamOutput(Probe& p) : probe_(p) {}
        bool supports(const DeviceFormat& f) override { return f.type == SampleType::Dsd8; }
        void open(const DeviceFormat& f, IRenderSource* source) override {
            probe_.format = f;
            probe_.source = source;
        }
        void start() override {}
        void pause() override {}
        void close() override { probe_.source = nullptr; }
        OutputStatus status() const override { return {"stream", 0, ""}; }

    private:
        Probe& probe_;
    };
    Settings settings;
    settings.backend = Backend::HQPlayer;
    PlaybackEngine engine(settings, [&](const Settings&) { return std::make_unique<StreamOutput>(probe); });
    engine.openAndPlay(dsfFile("streamed", rawDsd(size_t(kDsd64Frames) * 3, 2, 24)));
    engine.waitIdle();
    ASSERT_TRUE(probe.source);
    ASSERT_EQ(probe.format.type, SampleType::Dsd8);
    engine.pause();
    engine.waitIdle();
    std::vector<uint8_t> buffer(size_t(4096) * probe.format.bytesPerFrame());
    for (int i = 0; i < 20; ++i) EXPECT_EQ(probe.source->render(buffer.data(), 4096), 0U) << "render " << i;
    engine.stop();
    engine.waitIdle();
}

TEST(DsdPlayback, NativeRequestFallsBackToDopNeverToPcm) {
    const Bytes raw = rawDsd(5000, 2, 23);
    Settings settings;
    settings.backend = Backend::Asio;
    const auto played = play(dsfFile("fallback", raw), settings,
                             [](const DeviceFormat& f) { return f.type == SampleType::Int32 && f.sampleRate == 176400; });
    ASSERT_FALSE(played.snapshot.error) << played.snapshot.errorDetail;
    ASSERT_TRUE(played.plan);
    EXPECT_EQ(played.plan->dsd, DsdPath::Dop);
    expectDop(played, raw);

    settings.asio.dsdOutput = DsdOutput::Dop;
    const auto refused =
        play(dsfFile("fallback", raw), settings, [](const DeviceFormat& f) { return f.type == SampleType::Dsd8; });
    EXPECT_EQ(refused.snapshot.error, ErrorCode::FormatNotSupported);
}

// A network player that declares no DSD, as the DMP-A6 and the KECES do, is sent DSD as DoP, as a USB device is, by
// default or with DoP chosen, and as PCM once that is chosen for one that does not decode DoP (the KECES).
TEST(DsdPlayback, ANetworkPlayerWithoutDsfTakesDopUnlessPcmIsChosen) {
    const Bytes raw = rawDsd(5000, 2, 25);
    Settings settings;
    settings.backend = Backend::Network;
    settings.convertDsdWhenUnsupported = true;
    const auto takes = [](const DeviceFormat& f) { return f.type == SampleType::Int24 && f.sampleRate <= 192000; };
    for (const DsdOutput mode : {DsdOutput::Native, DsdOutput::Dop}) {
        settings.network.dsdOutput = mode;
        const auto dop = play(dsfFile("network", raw), settings, takes);
        ASSERT_TRUE(dop.plan) << dop.snapshot.errorDetail;
        EXPECT_EQ(dop.plan->dsd, DsdPath::Dop) << int(mode);
        expectDop(dop, raw);
    }
    settings.network.dsdOutput = DsdOutput::Pcm;
    const auto converted = play(dsfFile("network", raw), settings, takes);
    ASSERT_TRUE(converted.plan) << converted.snapshot.errorDetail;
    EXPECT_EQ(converted.plan->dsd, DsdPath::Pcm);
}

TEST(DsdPlayback, SeekStartsAtTheRequestedByteFrame) {
    const Bytes raw = rawDsd(3 * 4096 + 500, 2, 24);
    const auto played =
        play(dsfFile("seek", raw), Settings{}, [](const DeviceFormat& f) { return dopDevice(f, SampleType::Int24In32); }, 4097);
    ASSERT_FALSE(played.snapshot.error) << played.snapshot.errorDetail;
    expectDop(played, raw, 4097);
}

TEST(DsdPlayback, MonoIsDuplicatedAndSurroundIsSkippedWithANotice) {
    const Bytes mono = rawDsd(3000, 1, 25);
    const auto played =
        play(dsfFile("mono", mono, 1), Settings{}, [](const DeviceFormat& f) { return dopDevice(f, SampleType::Int24); });
    ASSERT_FALSE(played.snapshot.error) << played.snapshot.errorDetail;
    Bytes stereo;
    for (const uint8_t b : mono) stereo.insert(stereo.end(), {b, b});
    expectDop(played, stereo);

    const auto surround = play(dsfFile("surround", rawDsd(3000, 6, 26), 6), Settings{},
                               [](const DeviceFormat& f) { return dopDevice(f, SampleType::Int24); });
    EXPECT_EQ(surround.snapshot.error, ErrorCode::FormatNotSupported);
}

TEST(DsdPlayback, Dsd512DopIsRefusedOnA768kDevice) {
    const auto played = play(dsfFile("dsd512", rawDsd(20000, 2, 27), 2, 8 * kDsd64), Settings{},
                             [](const DeviceFormat& f) { return dopDevice(f, SampleType::Int24In32); });
    EXPECT_EQ(played.snapshot.error, ErrorCode::FormatNotSupported);
    EXPECT_NE(played.snapshot.errorDetail.find("DSD512"), std::string::npos) << played.snapshot.errorDetail;
    EXPECT_NE(played.snapshot.errorDetail.find("1411.2 kHz"), std::string::npos) << played.snapshot.errorDetail;
}

namespace {

// Amplitude of the `frequency` component of the left channel (24-bit samples) over the middle half, by least squares.
double amplitudeAt(const std::vector<int32_t>& stereo, uint32_t rate, double frequency) {
    const size_t frames = stereo.size() / 2;
    double cc = 0, ss = 0, sc = 0, yc = 0, ys = 0;
    for (size_t i = frames / 4; i < frames * 3 / 4; i++) {
        const double w = 2 * std::numbers::pi * frequency * double(i) / rate;
        const double c = std::cos(w), s = std::sin(w), y = stereo[2 * i] / 8388608.0;
        cc += c * c, ss += s * s, sc += s * c, yc += y * c, ys += y * s;
    }
    const double det = cc * ss - sc * sc;
    const double a = (yc * ss - ys * sc) / det, b = (ys * cc - yc * sc) / det;
    return std::hypot(a, b);
}

std::vector<int32_t> unpack24(const Played& played) {
    const SampleType type = played.plan->format.type;
    std::vector<int32_t> samples(played.bytes.size() / bytesPerSample(type));
    unpackSamples(reinterpret_cast<const uint8_t*>(played.bytes.data()), samples.size(), 24, type, samples.data());
    return samples;
}

bool pcmDevice(const DeviceFormat& f, uint32_t maxRate = 192000) {
    return f.type == SampleType::Int24In32 && f.sampleRate <= maxRate;
}

} // namespace

// Native/DoP failure never converts on its own; "convert DSD when unsupported" or a "to PCM" output does.
TEST(DsdToPcm, ConversionNeedsExplicitPermission) {
    const auto dsd128 = dsfFile("pcm-dsd128", dsdSine(2 * kDsd64, 1000, 0.5, size_t(2 * kDsd64Frames * 3 / 10)), 2, 2 * kDsd64);
    const auto refused = play(dsd128, Settings{}, [](const DeviceFormat& f) { return pcmDevice(f); });
    EXPECT_EQ(refused.snapshot.error, ErrorCode::FormatNotSupported);
    EXPECT_NE(refused.snapshot.errorDetail.find("convert DSD when unsupported"), std::string::npos)
        << refused.snapshot.errorDetail;

    Settings fallback;
    fallback.convertDsdWhenUnsupported = true;
    const auto converted = play(dsd128, fallback, [](const DeviceFormat& f) { return pcmDevice(f); });
    ASSERT_FALSE(converted.snapshot.error) << converted.snapshot.errorDetail;
    ASSERT_TRUE(converted.plan);
    EXPECT_EQ(converted.plan->dsd, DsdPath::Pcm);
    EXPECT_EQ(converted.plan->state, PipelineState::Processed);
    EXPECT_EQ(converted.plan->format, (DeviceFormat{176400, 2, SampleType::Int24In32}));

    // "To PCM" converts even where DoP would work.
    Settings toPcm;
    toPcm.wasapi.dsdOutput = DsdOutput::Pcm;
    const auto dsd64 = dsfFile("pcm-dsd64", dsdSine(kDsd64, 1000, 0.5, size_t(kDsd64Frames * 3 / 10)));
    const auto chosen = play(dsd64, toPcm, [](const DeviceFormat& f) { return pcmDevice(f); });
    ASSERT_TRUE(chosen.plan);
    EXPECT_EQ(chosen.plan->dsd, DsdPath::Pcm);
    const auto dop = play(dsd64, Settings{}, [](const DeviceFormat& f) { return pcmDevice(f); });
    ASSERT_TRUE(dop.plan);
    EXPECT_EQ(dop.plan->dsd, DsdPath::Dop);
}

// 50% DSD modulation becomes a -6.02 dBFS sine at every configured rate; the rate setting picks the output rate.
TEST(DsdToPcm, KeepsTheLevelAtEveryConfiguredRate) {
    const auto file = dsfFile("pcm-level", dsdSine(kDsd64, 1000, 0.5, size_t(kDsd64Frames * 3 / 10)));
    for (const uint32_t rate : kDsdPcmRates) {
        Settings settings;
        settings.wasapi.dsdOutput = DsdOutput::Pcm;
        settings.wasapi.dsdPcmRate = rate;
        const auto played = play(file, settings, [](const DeviceFormat& f) { return pcmDevice(f, 384000); });
        ASSERT_FALSE(played.snapshot.error) << played.snapshot.errorDetail;
        ASSERT_TRUE(played.plan);
        EXPECT_EQ(played.plan->format.sampleRate, rate);
        EXPECT_EQ(played.plan->resample, rate != 352800);
        const auto samples = unpack24(played);
        ASSERT_GT(samples.size(), size_t(rate / 5));
        const double level = 20 * std::log10(amplitudeAt(samples, rate, 1000) / 0.5);
        EXPECT_NEAR(level, 0.0, 0.02) << rate;
    }
}

// An output's highest DSD rate (docs/Plan.md §6): DSD above it is modulated again at that rate, raw DSD still, shown as
// processed with DSP bypassed; DoP follows the highest PCM rate, which needs 352.8 kHz for DSD128.
TEST(DsdPlayback, AHighestRateStepsDsdDown) {
    const SourceInfo dsd256{4 * kDsd64Frames, 2, 1, 1000};
    const auto any = [](const DeviceFormat&) { return true; };
    const auto native = negotiateDsd(dsd256, true, std::nullopt, any, 2 * kDsd64Frames);
    ASSERT_TRUE(native);
    EXPECT_EQ(native->format, (DeviceFormat{2 * kDsd64Frames, 2, SampleType::Dsd8}));
    EXPECT_TRUE(native->remodulate);
    EXPECT_EQ(native->state, PipelineState::Processed);
    const auto dop = negotiateDsd(dsd256, false, std::nullopt, any, kDsd64Frames);
    ASSERT_TRUE(dop);
    EXPECT_EQ(dop->format.sampleRate, 176400u);
    const auto under = negotiateDsd({kDsd64Frames, 2, 1, 1000}, false, std::nullopt, any, 2 * kDsd64Frames);
    ASSERT_TRUE(under);
    EXPECT_FALSE(under->remodulate);
    EXPECT_EQ(under->state, PipelineState::BitPerfect);
    // The PCM limit refuses the 352.8 kHz carrier of DSD128 and steps down to DSD64; native DSD ignores it.
    const auto upTo192k = [](const DeviceFormat& f) { return f.type != SampleType::Dsd8 && f.sampleRate <= 192000; };
    const auto stepped = negotiateDsd({2 * kDsd64Frames, 2, 1, 1000}, false, std::nullopt, upTo192k, 0, 192000);
    ASSERT_TRUE(stepped);
    EXPECT_EQ(stepped->format.sampleRate, 176400u);
    EXPECT_TRUE(stepped->remodulate);
    EXPECT_FALSE(negotiateDsd({2 * kDsd64Frames, 2, 1, 1000}, false, std::nullopt, upTo192k));
}

TEST(DsdPlayback, ALimitedOutputPlaysDsdModulatedAgain) {
    const auto frames = size_t(2 * kDsd64Frames * 3 / 10);
    const auto dsd128 = dsfFile("limit-dsd128", dsdSine(2 * kDsd64, 1000, 0.5, frames), 2, 2 * kDsd64);
    const auto dop = [](const DeviceFormat& f) { return dopDevice(f, SampleType::Int24); };
    const auto plain = play(dsd128, Settings{}, dop);
    ASSERT_TRUE(plain.plan);
    EXPECT_EQ(plain.plan->format.sampleRate, 352800u);
    EXPECT_FALSE(plain.plan->remodulate);

    for (const bool byPcmLimit : {false, true}) {
        Settings limited;
        (byPcmLimit ? limited.wasapi.maxSampleRate : limited.wasapi.maxDsdRate) = byPcmLimit ? 192000 : 64;
        const auto played = play(dsd128, limited, dop);
        ASSERT_FALSE(played.snapshot.error) << played.snapshot.errorDetail;
        ASSERT_TRUE(played.plan);
        EXPECT_EQ(played.plan->dsd, DsdPath::Dop);
        EXPECT_TRUE(played.plan->remodulate);
        EXPECT_EQ(played.plan->format, (DeviceFormat{176400, 2, SampleType::Int24}));
        EXPECT_EQ(played.plan->state, PipelineState::Processed);
        // Half the DoP frames of the source's, markers alternating, the sine's ones and zeros balanced.
        const size_t dopFrames = played.bytes.size() / 6;
        EXPECT_GE(dopFrames, frames / 4);
        size_t ones = 0, bits = 0;
        for (size_t f = 0; f < frames / 4; f++) {
            const auto marker = uint8_t(played.bytes[f * 6 + 2]);
            ASSERT_TRUE(marker == 0x05 || marker == 0xFA) << "frame " << f;
            if (f) ASSERT_NE(marker, uint8_t(played.bytes[(f - 1) * 6 + 2])) << "frame " << f;
            for (const size_t offset : {0, 1}) {
                ones += std::popcount(uint8_t(played.bytes[f * 6 + offset]));
                bits += 8;
            }
        }
        EXPECT_NEAR(double(ones) / double(bits), 0.5, 0.01);
    }

    Settings asio;
    asio.backend = Backend::Asio;
    asio.asio.maxDsdRate = 64;
    const auto native = play(dsd128, asio, [](const DeviceFormat& f) { return f.type == SampleType::Dsd8; });
    ASSERT_FALSE(native.snapshot.error) << native.snapshot.errorDetail;
    ASSERT_TRUE(native.plan);
    EXPECT_EQ(native.plan->dsd, DsdPath::Native);
    EXPECT_EQ(native.plan->format, (DeviceFormat{kDsd64Frames, 2, SampleType::Dsd8}));
    EXPECT_TRUE(native.plan->remodulate);
}
