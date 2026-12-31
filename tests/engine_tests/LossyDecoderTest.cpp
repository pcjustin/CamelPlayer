// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <numbers>
#include <span>
#include <string>
#include <thread>
#include <utility>

#include "Engine/decode/DecoderImpl.h"
#include "Engine/decode/FormatProbe.h"
#include "Engine/decode/IDecoder.h"
#include "Engine/PlaybackEngine.h"
#include "Engine/SamplePacker.h"
#include "OutputBridge/CaptureOutput.h"
#include "LameFixture.h"
#include "TestUtil.h"

using namespace camel;
using namespace camel::audio;

namespace {

constexpr uint32_t kRate = 44100, kBits = 24, kChannels = 2;
constexpr double kSeconds = 3.0;

// Tolerances (docs/Plan.md §12). Measured: SNR 54.5 dB for AAC-LC at 256 kbit/s and 76 dB for MP3 at 320 kbit/s.
constexpr double kMinSnrDb = 45.0;

// Two inharmonic, slowly modulated tones: no period short enough to make the lag search ambiguous.
std::vector<int32_t> signal(double amplitude = 1.0) {
    const auto frames = size_t(kSeconds * kRate);
    std::vector<int32_t> out(frames * kChannels);
    const double full = std::ldexp(1.0, int(kBits) - 1) - 1;
    for (size_t i = 0; i < frames; i++)
        for (uint32_t c = 0; c < kChannels; c++) {
            const double t = double(i) / kRate;
            const double phase = 0.4 * c;
            const double v =
                0.35 * std::sin(2 * std::numbers::pi * 440.7 * t + 0.3 * std::sin(2 * std::numbers::pi * 0.7 * t) + phase) +
                0.25 * std::sin(2 * std::numbers::pi * 1987.3 * t + phase) *
                    (0.6 + 0.4 * std::sin(2 * std::numbers::pi * 1.9 * t));
            out[i * kChannels + c] = int32_t(std::lround(amplitude * v * full));
        }
    return out;
}

struct Fixture {
    const char* name;
    AudioFormat format;
    bool trimMetadata;
};
const Fixture kFixtures[] = {{"aac.m4a", AudioFormat::Aac, true},
                             {"aac.aac", AudioFormat::Aac, false},
                             {"mp3-lame.mp3", AudioFormat::Mp3, true},
                             {"mp3-notag.mp3", AudioFormat::Mp3, false}};

std::filesystem::path path(const Fixture& f) {
    return testutil::tempDir() / (std::string("lossy-") + f.name);
}

const std::vector<int32_t>& reference() {
    static std::once_flag once;
    static std::vector<int32_t> pcm;
    std::call_once(once, [] {
        pcm = signal();
        testutil::copyFixture("aac.m4a", path(kFixtures[0]));
        testutil::copyFixture("aac.aac", path(kFixtures[1]));
        testutil::writeMp3(path(kFixtures[2]), pcm, kRate, kBits, kChannels, true);
        testutil::writeMp3(path(kFixtures[3]), pcm, kRate, kBits, kChannels, false);
    });
    return pcm;
}

double loudness(std::span<const int32_t> samples) {
    double sum = 0;
    for (const int32_t sample : samples) sum += double(sample) * sample;
    return 10 * std::log10(sum / double(samples.size()) + 1e-9);
}

std::vector<int32_t> decodeAll(IDecoder& decoder) {
    std::vector<int32_t> samples, buffer(size_t(4096) * decoder.info().channels);
    while (const size_t n = decoder.read(buffer.data(), 4096))
        samples.insert(samples.end(), buffer.begin(), buffer.begin() + std::ptrdiff_t(n * decoder.info().channels));
    return samples;
}

// The lag (frames) at which `got` best matches `ref` on channel 0, searched over +-`range`.
int bestLag(const std::vector<int32_t>& ref, const std::vector<int32_t>& got, int range) {
    const size_t frames = std::min(ref.size(), got.size()) / kChannels;
    double best = -1e300;
    int lag = 0;
    for (int l = -range; l <= range; l++) {
        double sum = 0;
        for (size_t i = size_t(range) + kRate / 2; i + size_t(range) < frames; i += 7)
            sum += double(ref[i * kChannels]) * double(got[(i + size_t(int64_t(l))) * kChannels]);
        if (sum > best) {
            best = sum;
            lag = l;
        }
    }
    return lag;
}

double snrDb(const std::vector<int32_t>& ref, const std::vector<int32_t>& got) {
    double signal = 0, noise = 0;
    const size_t edge = size_t(2048) * kChannels;
    for (size_t i = edge; i + edge < std::min(ref.size(), got.size()); i++) {
        signal += double(ref[i]) * ref[i];
        noise += (double(got[i]) - ref[i]) * (double(got[i]) - ref[i]);
    }
    return 10 * std::log10(signal / std::max(noise, 1.0));
}

int32_t maxDifference(const std::vector<int32_t>& a, const std::vector<int32_t>& b) {
    int32_t worst = 0;
    for (size_t i = 0; i < std::min(a.size(), b.size()); i++) worst = std::max(worst, std::abs(a[i] - b[i]));
    return worst;
}

std::string readFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::filesystem::path writeFile(const std::string& name, const std::string& bytes) {
    const auto path = testutil::tempDir() / ("lossy-" + name);
    std::ofstream(path, std::ios::binary | std::ios::trunc) << bytes;
    return path;
}

std::filesystem::path vbrMp3(bool lameTag) {
    static std::once_flag once;
    const auto tagged = testutil::tempDir() / "lossy-vbr.mp3";
    const auto untagged = testutil::tempDir() / "lossy-vbr-notag.mp3";
    std::call_once(once, [&] {
        std::vector<int32_t> pcm(size_t(kRate) * 120 * kChannels);
        uint32_t seed = 1;
        for (size_t i = 0; i < pcm.size(); i++) {
            seed = seed * 1664525u + 1013904223u;
            const int32_t noise = int32_t(seed >> 9) - (1 << 22); // within 24 bits
            pcm[i] = (i / kChannels / kRate) % 2 ? noise / 4 : noise / 64;
        }
        testutil::writeMp3(tagged, pcm, kRate, kBits, kChannels, true, true);
        testutil::writeMp3(untagged, pcm, kRate, kBits, kChannels, false, true);
    });
    return lameTag ? tagged : untagged;
}

std::string be32(uint32_t v) {
    return {char(v >> 24), char(v >> 16), char(v >> 8), char(v)};
}

uint32_t be32At(const std::string& b, size_t at) {
    return (uint32_t(uint8_t(b[at])) << 24) | (uint32_t(uint8_t(b[at + 1])) << 16) | (uint32_t(uint8_t(b[at + 2])) << 8) |
           uint8_t(b[at + 3]);
}

// Changes the size of the box whose type is at `type` by `bytes`.
void grow(std::string& b, size_t type, int64_t bytes) {
    b.replace(type - 4, 4, be32(uint32_t(int64_t(be32At(b, type - 4)) + bytes)));
}

std::string id3(size_t size) {
    return std::string("ID3\4\0\0", 6) + char((size >> 21) & 0x7f) + char((size >> 14) & 0x7f) + char((size >> 7) & 0x7f) +
           char(size & 0x7f) + std::string(size, '\0');
}

std::filesystem::path taggedVbrMp3() {
    return writeFile("tagged-vbr.mp3", id3(300000) + readFile(vbrMp3(true)));
}

std::string be16(uint32_t v) {
    return {char(v >> 8), char(v)};
}

// LAME's VBR file behind a VBRI frame whose table, as a Fraunhofer encoder writes it, counts the bytes of every run of
// 32 frames from the VBRI frame on, that frame the first; checked against the owner's VBRI files.
std::filesystem::path vbriMp3() {
    const auto plain = readFile(vbrMp3(false));
    std::vector<size_t> starts; // where each frame of `plain` starts
    for (size_t at = 0; at + 4 <= plain.size();) {
        const auto* h = reinterpret_cast<const uint8_t*>(plain.data() + at);
        if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) break;
        static constexpr size_t kKbps[] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
        starts.push_back(at);
        at += 144000 * kKbps[h[2] >> 4] / 44100 + ((h[2] >> 1) & 1);
    }
    constexpr size_t kVbriFrame = 1044, kRun = 32; // 320 kbit/s without padding
    const size_t frames = starts.size() + 1;
    const auto where = [&](size_t frame) {
        return frame == 0 ? 0 : frame < frames ? kVbriFrame + starts[frame - 1] : kVbriFrame + plain.size();
    };
    std::string table;
    const size_t entries = (frames + kRun - 1) / kRun;
    for (size_t e = 0; e < entries; e++) table += be16(uint32_t(where(std::min((e + 1) * kRun, frames)) - where(e * kRun)));
    std::string vbri = plain.substr(0, 4) + std::string(kVbriFrame - 4, '\0');
    vbri[2] = char((vbri[2] & 0x0D) | 0xE0); // 320 kbit/s, no padding
    const std::string header = "VBRI" + be16(1) + be16(0) + be16(75) + be32(uint32_t(kVbriFrame + plain.size())) +
                               be32(uint32_t(frames)) + be16(uint32_t(entries)) + be16(1) + be16(2) + be16(kRun) + table;
    EXPECT_LE(36 + header.size(), kVbriFrame);
    vbri.replace(36, header.size(), header);
    return writeFile("vbri-table.mp3", vbri + plain);
}

// Where the movie box of FFmpeg's M4A starts; it follows the media data, so growing it moves no chunk offset.
size_t movieBox(const std::string& m4a) {
    const size_t type = m4a.rfind("moov");
    EXPECT_NE(type, std::string::npos);
    EXPECT_EQ(type - 4 + be32At(m4a, type - 4), m4a.size());
    return type;
}

void expectSameSound(const std::filesystem::path& file, const std::filesystem::path& original) {
    EXPECT_EQ(probeFormat(file), probeFormat(original)) << file.filename();
    EXPECT_EQ(decodeAll(*openDecoder(file)), decodeAll(*openDecoder(original))) << file.filename();
}

std::string caseName(const ::testing::TestParamInfo<size_t>& info) {
    std::string name = kFixtures[info.param].name;
    std::replace(name.begin(), name.end(), '-', '_');
    std::replace(name.begin(), name.end(), '.', '_');
    return name;
}

} // namespace

class LossyDecoder : public ::testing::TestWithParam<size_t> {};

TEST_P(LossyDecoder, MatchesTheSourceWithinTolerance) {
    const auto& fixture = kFixtures[GetParam()];
    const auto& source = reference();
    EXPECT_EQ(probeFormat(path(fixture)), fixture.format);
    auto decoder = openDecoder(path(fixture));
    EXPECT_EQ(decoder->info().sampleRate, kRate);
    EXPECT_EQ(decoder->info().channels, kChannels);
    EXPECT_EQ(decoder->info().bitsPerSample, 24u);
    const auto got = decodeAll(*decoder);
    const int lag = bestLag(source, got, 2500);
    // A length is exact or reported as unknown (0); the Engine treats a nonzero length as a promise.
    EXPECT_TRUE(decoder->info().totalFrames == got.size() / kChannels || decoder->info().totalFrames == 0);
    if (!fixture.trimMetadata) return; // disclosed: no sample-exact claim without trim metadata (docs/Plan.md §5.4)
    EXPECT_EQ(got.size(), source.size()) << "delay and padding must be trimmed exactly once";
    EXPECT_EQ(decoder->info().totalFrames, source.size() / kChannels);
    EXPECT_EQ(lag, 0);
    EXPECT_GE(snrDb(source, got), kMinSnrDb);
}

TEST_P(LossyDecoder, SeekMatchesTheLinearDecode) {
    const auto& fixture = kFixtures[GetParam()];
    reference();
    auto linear = openDecoder(path(fixture));
    const auto all = decodeAll(*linear);
    const uint64_t frames = all.size() / kChannels;
    auto decoder = openDecoder(path(fixture));
    std::vector<int32_t> buffer(size_t(4096) * kChannels);
    int32_t worst = 0;
    for (const uint64_t target : {frames / 2 + 777, uint64_t(1), frames / 3, frames - 5000, uint64_t(0)}) {
        decoder->seek(target);
        const size_t want = size_t(std::min<uint64_t>(4096, frames - target));
        size_t got = 0;
        while (got < want) {
            const size_t n = decoder->read(buffer.data() + got * kChannels, want - got);
            ASSERT_GT(n, 0u) << "short read after seek to " << target;
            got += n;
        }
        const std::vector<int32_t> expected(all.begin() + std::ptrdiff_t(target * kChannels),
                                            all.begin() + std::ptrdiff_t((target + want) * kChannels));
        worst = std::max(worst, maxDifference(expected, std::vector<int32_t>(buffer.begin(),
                                                                             buffer.begin() + std::ptrdiff_t(want * kChannels))));
    }
    EXPECT_EQ(worst, 0);
}

INSTANTIATE_TEST_SUITE_P(Lossy, LossyDecoder, ::testing::Range(size_t(0), std::size(kFixtures)), caseName);

// Decoded overs clip to full scale instead of wrapping around.
TEST(LossyDecoderPolicy, OversClipInsteadOfWrapping) {
    const auto loud = signal(1.6);
    std::vector<int32_t> clipped(loud.size());
    const int32_t full = (1 << 23) - 1;
    for (size_t i = 0; i < loud.size(); i++) clipped[i] = std::clamp(loud[i], -full, full);
    const auto aac = testutil::tempDir() / "lossy-loud.m4a";
    const auto mp3 = testutil::tempDir() / "lossy-loud.mp3";
    testutil::copyFixture("aac-loud.m4a", aac);
    testutil::writeMp3(mp3, clipped, kRate, kBits, kChannels, true);
    for (const auto& [file, format] : {std::pair{aac, AudioFormat::Aac}, std::pair{mp3, AudioFormat::Mp3}}) {
        const auto got = decodeAll(*openDecoder(file));
        int32_t jump = 0;
        for (size_t i = kChannels; i < got.size(); i++) jump = std::max(jump, std::abs(got[i] - got[i - kChannels]));
        EXPECT_LT(jump, 1 << 22) << "wraps on " << file.filename();
    }
}

// The Rust Engine path hands each decoder's float output to the device, quantized once (docs/Plan.md §5.2: lossy
// source, no processing), for files with and without trim metadata.
TEST(LossyDecoderPolicy, PlaysThroughTheEngineUnchanged) {
    reference();
    for (const auto& fixture : kFixtures) {
        const auto expected = decodeAll(*openDecoder(path(fixture)));
        const auto out = testutil::tempDir() / "lossy-capture.raw";
        CaptureOptions options;
        options.file = out;
        options.accepts = [](const DeviceFormat& f) { return f.type == SampleType::Int32; };
        {
            PlaybackEngine engine(Settings{}, [&](const Settings&) { return createCaptureOutput(options); });
            engine.openAndPlay(path(fixture));
            engine.waitIdle();
            ASSERT_TRUE(engine.waitForState(PlayState::Stopped, std::chrono::seconds(30)));
            const auto snapshot = engine.snapshot();
            ASSERT_FALSE(snapshot.error) << fixture.name << ": " << snapshot.errorDetail;
            EXPECT_EQ(snapshot.format, fixture.format);
        }
        std::ifstream in(out, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        std::vector<int32_t> got(bytes.size() / 4);
        unpackSamples(reinterpret_cast<const uint8_t*>(bytes.data()), got.size(), 24, SampleType::Int32, got.data());
        // The Engine quantizes the float decode once with TPDF dither; the adapter read rounds the same samples.
        ASSERT_EQ(got.size(), expected.size()) << fixture.name;
        EXPECT_LE(maxDifference(got, expected), 1) << fixture.name;
        std::filesystem::remove(out);
    }
}

TEST(LossyDecoderPolicy, HeAacPlaysItsWholeLengthWhicheverRateItsTagCountsAt) {
    constexpr uint64_t kLengthInSeconds = 10;
    const auto atTheCoresRate = testutil::tempDir() / "he.m4a";
    testutil::copyFixture("aac-he.m4a", atTheCoresRate);
    auto bytes = readFile(atTheCoresRate);
    const std::string_view core = " 00000000 00000840 0000026C 0000000000035D54 ";
    const std::string_view full = " 00000000 00001080 000004D8 000000000006BAA8 ";
    const size_t tag = bytes.find(core);
    ASSERT_NE(tag, std::string::npos);
    const auto taggedAs = [&](const char* name, std::string_view text) {
        return writeFile(name, bytes.replace(tag, core.size(), text));
    };
    const auto atTheFullRate = taggedAs("he-full-rate.m4a", full);
    const auto aPacketMore = taggedAs("he-packet-more.m4a", " 00000000 00000840 0000066C 0000000000035D54 ");
    const auto noPadding = taggedAs("he-no-padding.m4a", " 00000000 00000AAC 00000000 0000000000035D54 ");
    const auto noPaddingAtTheFullRate = taggedAs("he-no-padding-full.m4a", " 00000000 00001558 00000000 000000000006BAA8 ");
    for (const auto& file : {atTheCoresRate, atTheFullRate, aPacketMore, noPadding, noPaddingAtTheFullRate}) {
        const auto decoder = openDecoder(file);
        const auto info = decoder->info();
        EXPECT_EQ(info.totalFrames, kLengthInSeconds * info.sampleRate) << file.filename();
        EXPECT_EQ(probeAacInfo(file).totalFrames, info.totalFrames) << file.filename();
        std::vector<int32_t> samples(size_t(info.totalFrames + 1) * info.channels);
        size_t frames = 0;
        while (const size_t got = decoder->read(samples.data() + frames * info.channels, info.totalFrames + 1 - frames))
            frames += got;
        EXPECT_EQ(frames, info.totalFrames) << file.filename();
        const auto lastTenth = samples.begin() + ptrdiff_t((frames - info.sampleRate / 10) * info.channels);
        EXPECT_GT(*std::max_element(lastTenth, samples.begin() + ptrdiff_t(frames * info.channels)), 0) << file.filename();
    }
}

TEST(LossyDecoderPolicy, HeAacPlaysAtItsFullRateAndInStereo) {
    constexpr uint64_t kPacketFrames = 2048;
    const auto v1 = testutil::tempDir() / "he-v1.m4a";
    const auto v2 = testutil::tempDir() / "he-v2.aac";
    testutil::copyFixture("aac-he.m4a", v1);
    testutil::copyFixture("aac-he-v2.aac", v2);
    for (const auto& [file, frames] : {std::pair{v1, uint64_t(441'000)}, std::pair{v2, 44 * kPacketFrames}}) {
        const auto decoder = openDecoder(file);
        EXPECT_EQ(decoder->info().sampleRate, 44'100U) << file.filename();
        EXPECT_EQ(decoder->info().channels, 2U) << file.filename();
        EXPECT_EQ(decodeAll(*decoder).size() / 2, frames) << file.filename();
        EXPECT_TRUE(decoder->damage().empty()) << file.filename();
    }
}

TEST(LossyDecoderPolicy, HeAacStartsWithItsFirstSound) {
    const auto file = testutil::tempDir() / "he-start.m4a";
    testutil::copyFixture("aac-he.m4a", file);
    const auto decoder = openDecoder(file);
    const auto all = decodeAll(*decoder);
    const std::span<const int32_t> sound(all);
    EXPECT_NEAR(loudness(sound.first(1800)), loudness(sound.subspan(200'000, 20'000)), 3);
}

TEST(LossyDecoderPolicy, HeAacSoundsWholeRightAfterASeek) {
    for (const char* name : {"aac-he.m4a", "aac-he-v2.aac"}) {
        const auto file = testutil::tempDir() / name;
        testutil::copyFixture(name, file);
        const auto decoder = openDecoder(file);
        const auto all = decodeAll(*decoder);
        const uint64_t frames = all.size() / 2;
        for (const uint64_t target : {frames / 2 + 777, frames * 3 / 4, frames / 3, uint64_t(1), frames - 5000}) {
            decoder->seek(target);
            const auto got = decodeAll(*decoder);
            ASSERT_EQ(got.size(), (frames - target) * 2) << name << " at " << target;
            const size_t compared = std::min<size_t>(got.size(), 8192);
            std::vector<int32_t> wrong(compared);
            for (size_t i = 0; i < compared; i++) wrong[i] = got[i] - all[size_t(target) * 2 + i];
            EXPECT_LT(loudness(wrong), loudness(std::span(got).first(compared)) - 40) << name << " at " << target;
        }
        EXPECT_THROW(decoder->seek(frames), Error) << name;
    }
}

#ifdef __APPLE__
TEST(LossyDecoderPolicy, HeAacSeeksToExactlyWhatItPlaysThere) {
    for (const char* name : {"aac-he.m4a", "aac-he-v2.aac"}) {
        const auto file = testutil::tempDir() / name;
        testutil::copyFixture(name, file);
        const auto decoder = openDecoder(file);
        const auto all = decodeAll(*decoder);
        const uint64_t frames = all.size() / 2;
        for (const uint64_t target :
             {frames / 2 + 777, uint64_t(0), uint64_t(1), uint64_t(1086), frames / 3, frames - 900, frames - 1}) {
            decoder->seek(target);
            EXPECT_EQ(decodeAll(*decoder), std::vector<int32_t>(all.begin() + ptrdiff_t(target * 2), all.end()))
                << name << " at " << target;
        }
        EXPECT_THROW(decoder->seek(frames), Error) << name;
    }
}
#endif

TEST(LossyDecoderPolicy, AFileCutShorterThanItsTagPlaysToItsEnd) {
    const auto original = testutil::tempDir() / "he-uncut.m4a";
    testutil::copyFixture("aac-he.m4a", original);
    auto bytes = readFile(original);
    const std::string_view real = " 00000000 00000840 0000026C 0000000000035D54 ";
    const std::string_view longer = " 00000000 00000840 0000026C 00000000000C3500 ";
    const size_t tag = bytes.find(real);
    ASSERT_NE(tag, std::string::npos);
    bytes.replace(tag, real.size(), longer);
    const auto file = writeFile("he-cut.m4a", bytes);
    const auto decoder = openDecoder(file);
    const auto channels = decoder->info().channels;
    EXPECT_GE(decodeAll(*decoder).size() / channels, uint64_t(10) * decoder->info().sampleRate);
}

TEST(LossyDecoderPolicy, AnEditListCountingPastItsBoxHasOnlyTheEditsItHolds) {
    reference();
    const auto original = path(kFixtures[0]);
    auto bytes = readFile(original);
    const size_t elst = bytes.find("elst");
    ASSERT_NE(elst, std::string::npos);
    ASSERT_EQ(be32At(bytes, elst + 8), 1U) << "the fixture has one edit";
    const auto trim = mp4EncoderTrim(original, kRate);
    ASSERT_TRUE(trim);
    for (const uint32_t count : {2U, 0xFFFFFFFFU}) {
        bytes.replace(elst + 8, 4, be32(count));
        const auto found = mp4EncoderTrim(writeFile("edit-count.m4a", bytes), kRate);
        ASSERT_TRUE(found) << count;
        EXPECT_EQ(found->priming, trim->priming) << count;
        EXPECT_EQ(found->frames, trim->frames) << count;
    }
}

// An edit that starts past the end of the stream, as a damaged edit list may say, leaves nothing to trim: the file plays
// whole, as it would without the edit.
TEST(LossyDecoderPolicy, AnEditStartingPastTheStreamIsIgnored) {
    reference();
    auto bytes = readFile(path(kFixtures[0]));
    const size_t elst = bytes.find("elst");
    ASSERT_NE(elst, std::string::npos);
    ASSERT_EQ(bytes[elst + 4], 0) << "the fixture's edits are 32-bit";
    bytes.replace(elst + 16, 4, be32(0x7FFFFFF0U));
    const auto file = writeFile("edit-past.m4a", bytes);
    std::unique_ptr<IDecoder> decoder;
    ASSERT_NO_THROW(decoder = openDecoder(file));
    EXPECT_GE(decodeAll(*decoder).size(), reference().size());
}

// An edit of length 0, as a fragmented or empty_moov M4A has, says nothing of where the sound ends: the file plays whole.
TEST(LossyDecoderPolicy, AnEditOfLengthZeroIsIgnored) {
    reference();
    auto bytes = readFile(path(kFixtures[0]));
    const size_t elst = bytes.find("elst");
    ASSERT_NE(elst, std::string::npos);
    ASSERT_EQ(be32At(bytes, elst + 8), 1U) << "the fixture has one edit";
    const size_t durationBytes = bytes[elst + 4] == 1 ? 8 : 4;
    bytes.replace(elst + 12, durationBytes, std::string(durationBytes, '\0'));
    const auto file = writeFile("edit-zero.m4a", bytes);
    auto decoder = openDecoder(file);
    const auto got = decodeAll(*decoder);
    EXPECT_GE(got.size(), reference().size());
    EXPECT_EQ(decoder->info().totalFrames, got.size() / kChannels);
    EXPECT_GE(probeAacInfo(file).totalFrames, reference().size() / kChannels) << "the length the library shows";
    const auto out = testutil::tempDir() / "lossy-edit-zero.raw";
    CaptureOptions options;
    options.file = out;
    options.accepts = [](const DeviceFormat& f) { return f.type == SampleType::Int32; };
    {
        PlaybackEngine engine(Settings{}, [&](const Settings&) { return createCaptureOutput(options); });
        engine.openAndPlay(file);
        engine.waitIdle();
        ASSERT_TRUE(engine.waitForState(PlayState::Stopped, std::chrono::seconds(30)));
        EXPECT_FALSE(engine.snapshot().error) << engine.snapshot().errorDetail;
    }
    EXPECT_EQ(std::filesystem::file_size(out) / 4 / kChannels, decodeAll(*openDecoder(file)).size() / kChannels);
}

double toneLevel(const std::vector<int32_t>& samples, uint32_t channels, uint32_t channel, double frequency, uint32_t rate) {
    double sine = 0;
    double cosine = 0;
    for (size_t i = 4096; i * channels < samples.size(); i++) {
        const double phase = 2 * std::numbers::pi * frequency * double(i) / rate;
        const double value = samples[i * channels + channel];
        sine += value * std::sin(phase);
        cosine += value * std::cos(phase);
    }
    return std::hypot(sine, cosine);
}

void expectExactSeeks(const std::filesystem::path& file, const std::vector<int32_t>& all) {
    auto decoder = openDecoder(file);
    const size_t channels = decoder->info().channels;
    const size_t frames = all.size() / channels;
    for (const size_t target : {frames / 2 + 77, size_t(1), frames - 100, size_t(0)}) {
        decoder->seek(target);
        const auto rest = decodeAll(*decoder);
        const std::vector<int32_t> expected(all.begin() + std::ptrdiff_t(target * channels), all.end());
        EXPECT_TRUE(rest == expected) << "after a seek to " << target;
    }
}

TEST(LossyDecoderPolicy, AacOfSixChannelsKeepsTheWaveOrder) {
    const auto file = testutil::tempDir() / "six.m4a";
    testutil::copyFixture("aac-six.m4a", file);
    const auto decoder = openDecoder(file);
    ASSERT_EQ(decoder->info().channels, 6u);
    EXPECT_EQ(decoder->info().sampleRate, 48'000u);
    EXPECT_EQ(decoder->info().channelMask, 0x3Fu);
    const auto all = decodeAll(*decoder);
    const std::vector<double> tones{300, 400, 500, 50, 600, 700};
    for (uint32_t channel = 0; channel < 6; channel++)
        for (uint32_t tone = 0; tone < 6; tone++)
            if (tone != channel) {
                EXPECT_GT(toneLevel(all, 6, channel, tones[channel], 48'000),
                          10 * toneLevel(all, 6, channel, tones[tone], 48'000))
                    << "channel " << channel << " against " << tones[tone] << " Hz";
            }
    expectExactSeeks(file, all);
}

TEST(LossyDecoderPolicy, AacOfALowRateKeepsItsRateAndChannels) {
    const auto file = testutil::tempDir() / "22k-mono.m4a";
    testutil::copyFixture("aac-22k-mono.m4a", file);
    const auto decoder = openDecoder(file);
    EXPECT_EQ(decoder->info().sampleRate, 22'050u);
    EXPECT_EQ(decoder->info().channels, 1u);
    const auto all = decodeAll(*decoder);
    const auto stored = readFile(testutil::fixtureFile("aac-22k-mono.f32"));
    std::vector<float> symphonia(stored.size() / sizeof(float));
    std::memcpy(symphonia.data(), stored.data(), symphonia.size() * sizeof(float));
    ASSERT_EQ(all.size(), symphonia.size());
    double worst = 0;
    for (size_t i = 0; i < all.size(); i++)
        worst = std::max(worst, std::abs(std::ldexp(double(all[i]), 1 - int(kBits)) - double(symphonia[i])));
    EXPECT_LT(worst, 1e-5);
    expectExactSeeks(file, all);
}

TEST(LossyDecoderPolicy, AacOfEveryRateAndLayoutDecodesAsTheSystemDecodesIt) {
    constexpr double kLeastAgreementDb = 80;
#ifdef _WIN32
    constexpr double kLeastAgreementOnHighsDb = 30;
#else
    constexpr double kLeastAgreementOnHighsDb = kLeastAgreementDb;
#endif
    constexpr double kMostNoiseDifferenceDb = 0.1;
    constexpr size_t kSystemsSilentEnd = 962;
    const auto floats = [](IDecoder& decoder) {
        std::vector<float> all, chunk(size_t(4096) * decoder.info().channels);
        while (const size_t got = decoder.readFloat(chunk.data(), 4096))
            all.insert(all.end(), chunk.begin(), chunk.begin() + ptrdiff_t(got * decoder.info().channels));
        return all;
    };
    for (const char* name :
         {"8000-2", "11025-2", "12000-2", "16000-2", "22050-2", "24000-2", "32000-2", "44100-2", "48000-2", "64000-2", "88200-2",
          "96000-2", "48000-1", "48000-3", "48000-5", "48000-6", "noise", "he", "he-v2"}) {
        const bool highs = std::string_view(name).starts_with("he");
        const auto file =
            testutil::fixtureFile(highs ? std::string("aac-") + name + (name == std::string_view("he") ? ".m4a" : ".aac")
                                        : std::string("aac-tools-") + name + ".aac");
        const auto ours = openCamelCodec(file, AudioFormat::Aac, kBits), systems = openSystemAac(file, kBits);
        const uint32_t channels = ours->info().channels;
        ASSERT_EQ(ours->info().sampleRate, systems->info().sampleRate) << name;
        ASSERT_EQ(channels, systems->info().channels) << name;
        EXPECT_EQ(ours->info().channelMask, systems->info().channelMask) << name;
        EXPECT_EQ(ours->estimatedFrames(), systems->estimatedFrames()) << name;
        const auto got = floats(*ours), wanted = floats(*systems);
        ASSERT_EQ(got.size(), wanted.size()) << name;
        EXPECT_TRUE(ours->damage().empty()) << name;
        EXPECT_TRUE(systems->damage().empty()) << name;
        const size_t end = got.size() - (highs ? kSystemsSilentEnd * channels : 0);
        for (uint32_t c = 0; c < channels; c++) {
            double level = 0, systemsLevel = 0, difference = 0;
            for (size_t i = c; i < end; i += channels) {
                level += std::pow(double(got[i]), 2);
                systemsLevel += std::pow(double(wanted[i]), 2);
                difference += std::pow(double(got[i]) - double(wanted[i]), 2);
            }
            EXPECT_NEAR(10 * std::log10(level / systemsLevel), 0, kMostNoiseDifferenceDb) << name << " channel " << c;
            if (std::string_view(name) != "noise") {
                EXPECT_GT(10 * std::log10(systemsLevel / difference), highs ? kLeastAgreementOnHighsDb : kLeastAgreementDb)
                    << name << " channel " << c;
            }
        }
    }
}

TEST(LossyDecoderPolicy, AFragmentedAacMoviePlaysWhole) {
    const auto file = testutil::tempDir() / "fragmented.m4a";
    testutil::copyFixture("aac-fragmented.m4a", file);
    const auto decoder = openDecoder(file);
    const auto all = decodeAll(*decoder);
    EXPECT_GE(all.size() / kChannels, 11'025u);
    expectExactSeeks(file, all);
}

// Two MP3 files that declare their delay and padding follow each other with no gap and no extra frames.
TEST(LossyDecoderPolicy, TrimmedMp3TracksAreGapless) {
    reference();
    const auto second = testutil::tempDir() / "lossy-second.mp3";
    testutil::writeMp3(second, signal(0.5), kRate, kBits, kChannels, true);
    const auto out = testutil::tempDir() / "lossy-gapless.raw";
    CaptureOptions options;
    options.file = out;
    options.accepts = [](const DeviceFormat& f) { return f.type == SampleType::Int32; };
    options.realtime = true; // the second track is queued while the first plays
    {
        PlaybackEngine engine(Settings{}, [&](const Settings&) { return createCaptureOutput(options); });
        engine.openAndPlay(path(kFixtures[2]));
        engine.waitIdle();
        bool queued = false;
        for (int i = 0; i < 400 && !queued; ++i) {
            queued = engine.queueNext(second);
            if (!queued) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ASSERT_TRUE(queued);
        ASSERT_TRUE(engine.waitForState(PlayState::Stopped, std::chrono::seconds(30)));
        EXPECT_EQ(engine.snapshot().transitions, 1u);
        EXPECT_FALSE(engine.snapshot().error) << engine.snapshot().errorDetail;
    }
    std::ifstream in(out, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    auto expected = decodeAll(*openDecoder(path(kFixtures[2])));
    const auto tail = decodeAll(*openDecoder(second));
    expected.insert(expected.end(), tail.begin(), tail.end());
    std::vector<int32_t> got(bytes.size() / 4);
    unpackSamples(reinterpret_cast<const uint8_t*>(bytes.data()), got.size(), 24, SampleType::Int32, got.data());
    EXPECT_EQ(got.size(), size_t(2 * kSeconds * kRate) * kChannels);
    ASSERT_EQ(got.size(), expected.size());
    EXPECT_LE(maxDifference(got, expected), 1); // dithered once by the Engine
    std::filesystem::remove(out);
}

// Taggers leave a second tag, padding or other bytes before the first frame; every decoder finds the same audio, and
// the LAME frame still declares its length.
TEST(LossyDecoderPolicy, Mp3PastStackedTagsPaddingAndOtherDataDecodesTheSame) {
    reference();
    const auto original = path(kFixtures[2]);
    const auto clean = readFile(original);
    ASSERT_EQ(uint8_t(clean[0]), 0xFF) << "the fixture starts with its first frame";
    std::string other(929, '\0');
    for (size_t i = 0; i < other.size(); i++) other[i] = char(0xA1 + i * 5 / 2 % 0x5E);
    for (const auto& [name, bytes] : {std::pair{"stacked.mp3", id3(40).append(id3(30)).append(clean)},
                                      std::pair{"padded.mp3", id3(40).append(1011, '\0').append(clean)},
                                      std::pair{"other.mp3", id3(40).append(other).append(clean)}}) {
        const auto file = writeFile(name, bytes);
        bool estimated = true;
        EXPECT_EQ(probeMp3Info(file, estimated).sampleRate, kRate) << name;
        EXPECT_FALSE(estimated) << name;
        expectSameSound(file, original);
    }
}

// The LAME file followed by the frames of the one without a LAME frame: the LAME frame declares too few.
std::filesystem::path shortDeclaredMp3() {
    reference();
    return writeFile("short-declared.mp3", readFile(path(kFixtures[2])) + readFile(path(kFixtures[3])));
}

// A file that holds more than its LAME frame declares plays to its end, and its length is what it holds.
TEST(LossyDecoderPolicy, AnMp3DeclaringTooFewFramesPlaysToItsEnd) {
    const auto file = shortDeclaredMp3();
    auto decoder = openDecoder(file);
    const uint64_t played = decodeAll(*decoder).size() / kChannels;
    EXPECT_EQ(decoder->info().totalFrames, played);
    EXPECT_NEAR(double(played), 265932.0, 3 * 1152.0) << "what mpg123 played; delay and padding meet in the middle";
}

// Cut short after encoding, the file holds less than its LAME frame declares: its length is what is there.
TEST(LossyDecoderPolicy, AnMp3DeclaringTooManyFramesEndsWhereItsAudioDoes) {
    reference();
    const auto file = testutil::tempDir() / "lossy-truncated.mp3";
    testaudio::writeTruncated(path(kFixtures[2]), file, 0.7);
    auto decoder = openDecoder(file);
    const uint64_t played = decodeAll(*decoder).size() / kChannels;
    EXPECT_EQ(decoder->info().totalFrames, played);
    EXPECT_NEAR(double(played), 92160.0, 1152.0) << "what mpg123 played";
}

TEST(LossyDecoderPolicy, TheEngineLearnsAnMp3sLengthWhileItPlays) {
    const auto file = shortDeclaredMp3();
    const auto expected = decodeAll(*openDecoder(file));
    const auto out = testutil::tempDir() / "lossy-learned.raw";
    CaptureOptions options;
    options.file = out;
    options.accepts = [](const DeviceFormat& f) { return f.type == SampleType::Int32; };
    options.realtime = true; // the control loop takes the length while the track plays
    {
        PlaybackEngine engine(Settings{}, [&](const Settings&) { return createCaptureOutput(options); });
        engine.openAndPlay(file);
        engine.waitIdle();
        ASSERT_TRUE(engine.waitForState(PlayState::Stopped, std::chrono::seconds(30)));
        const auto snapshot = engine.snapshot();
        ASSERT_FALSE(snapshot.error) << snapshot.errorDetail;
        ASSERT_TRUE(snapshot.source);
        EXPECT_EQ(snapshot.source->totalFrames, expected.size() / kChannels);
        EXPECT_EQ(snapshot.total, expected.size() / kChannels);
    }
    std::ifstream in(out, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    EXPECT_EQ(bytes.size() / 4, expected.size());
    std::filesystem::remove(out);
}

TEST(LossyDecoderPolicy, AVbriFrameIsNotPlayed) {
    reference();
    const auto plain = readFile(path(kFixtures[3]));
    const auto expected = decodeAll(*openDecoder(path(kFixtures[3])));
    std::string vbri = plain.substr(0, 4) + std::string(1044 - 4, '\0');
    vbri[2] = char(vbri[2] & ~0x02); // no padding: 1044 bytes at 320 kbit/s and 44.1 kHz
    const uint32_t frames = uint32_t(expected.size() / kChannels / 1152) + 1;
    vbri.replace(36, 18, "VBRI" + std::string("\0\1\0\0\0\x4b", 6) + be32(uint32_t(plain.size())) + be32(frames));
    const auto file = writeFile("vbri.mp3", vbri + plain);
    auto decoder = openDecoder(file);
    EXPECT_EQ(decoder->estimatedFrames(), expected.size() / kChannels);
    EXPECT_EQ(decodeAll(*decoder), expected);
}

TEST(LossyDecoderPolicy, AnMp3EndsAtALastFrameCutShort) {
    reference();
    const auto plain = readFile(path(kFixtures[3]));
    const auto file = writeFile("cut-last-frame.mp3", plain.substr(0, plain.size() - 300) + "TAG" + std::string(125, '\0'));
    std::vector<int32_t> decoded;
    EXPECT_NO_THROW(decoded = decodeAll(*openDecoder(file)));
    EXPECT_EQ(decoded.size() / kChannels, 132480U) << "as mpg123 played";
    const auto out = testutil::tempDir() / "lossy-cut-last-frame.raw";
    CaptureOptions options;
    options.file = out;
    options.accepts = [](const DeviceFormat& f) { return f.type == SampleType::Int32; };
    {
        PlaybackEngine engine(Settings{}, [&](const Settings&) { return createCaptureOutput(options); });
        engine.openAndPlay(file);
        engine.waitIdle();
        ASSERT_TRUE(engine.waitForState(PlayState::Stopped, std::chrono::seconds(30)));
        const auto snapshot = engine.snapshot();
        ASSERT_FALSE(snapshot.error) << snapshot.errorDetail;
        EXPECT_EQ(std::filesystem::file_size(out) / 4 / kChannels, snapshot.total);
    }
    std::filesystem::remove(out);
}

TEST(LossyDecoderPolicy, AVbrMp3PlaysWholeAndSeeksExactly) {
    const std::pair<std::filesystem::path, uint64_t> files[] = {
        {vbrMp3(true), 5292000}, {taggedVbrMp3(), 5292000}, {vbrMp3(false), 5293440}, {vbriMp3(), 5293440}};
    for (const auto& [file, frames] : files) {
        SCOPED_TRACE(file.filename().string());
        const auto all = decodeAll(*openDecoder(file));
        EXPECT_EQ(all.size() / kChannels, frames);
        expectExactSeeks(file, all);
    }
}

TEST(LossyDecoderPolicy, AHeaderlessVbrLengthIsEstimatedAcrossTheFile) {
    const auto file = vbrMp3(false);
    const uint64_t total = decodeAll(*openDecoder(file)).size() / kChannels;
    const auto decoder = openDecoder(file);
    ASSERT_EQ(decoder->info().totalFrames, 0u);
    const auto off = std::abs(double(decoder->estimatedFrames()) - double(total)) / kRate;
    std::printf("headerless VBR estimate: %.2f s off of %.1f s\n", off, double(total) / kRate);
    EXPECT_LT(off, 1.0);
}

TEST(LossyDecoderPolicy, AnApeTagIsLeftOutOfAnMp3sEstimate) {
    reference();
    const auto plain = readFile(path(kFixtures[3]));
    const uint64_t total = decodeAll(*openDecoder(path(kFixtures[3]))).size() / kChannels;
    const auto le32 = [](uint32_t v) { return std::string{char(v), char(v >> 8), char(v >> 16), char(v >> 24)}; };
    const std::string items(400000, 'c');
    const auto ape = [&](uint32_t flags) {
        return "APETAGEX" + le32(2000) + le32(uint32_t(items.size() + 32)) + le32(1) + le32(flags) + std::string(8, '\0');
    };
    const auto file =
        writeFile("ape-tag.mp3", plain + ape(0xA0000000) + items + ape(0x80000000) + "TAG" + std::string(125, '\0'));
    const auto decoder = openDecoder(file);
    const auto off = std::abs(double(decoder->estimatedFrames()) - double(total)) / kRate;
    std::printf("CBR behind an APE tag: %.2f s off\n", off);
    EXPECT_LT(off, 0.1);
    EXPECT_EQ(decodeAll(*openDecoder(file)).size() / kChannels, total);
}

TEST(LossyDecoderPolicy, AnMp3ShowsTheLibrarysLength) {
    const auto& source = reference();
    const auto file = writeFile("library-length.mp3", readFile(path(kFixtures[3])));
    const uint64_t known = source.size() / kChannels + 5000;
    rememberLibraryLength(file, known, true);
    auto decoder = openDecoder(file);
    EXPECT_EQ(decoder->info().totalFrames, 0U);
    EXPECT_EQ(decoder->estimatedFrames(), known);
    const uint64_t frames = decodeAll(*decoder).size() / kChannels;
    EXPECT_EQ(decoder->info().totalFrames, frames);
}

// Without a header an MP3's length is estimated from its size; a tag before the first frame, which cover art makes
// hundreds of kilobytes, is not audio and adds nothing to it.
TEST(LossyDecoderPolicy, AnMp3sEstimatedLengthLeavesOutTheTagBeforeIt) {
    reference();
    const auto plain = path(kFixtures[3]);
    const auto tagged = writeFile("headerless-behind-tag.mp3", id3(300000) + readFile(plain));
    bool estimated = false;
    const uint64_t expected = probeMp3Info(plain, estimated).totalFrames;
    EXPECT_TRUE(estimated);
    EXPECT_EQ(probeMp3Info(tagged, estimated).totalFrames, expected);
    EXPECT_EQ(openDecoder(tagged)->estimatedFrames(), expected);
}

// The first frame's side info is that of a real file's first frame, which counts more bits than the frame holds; the
// file still plays to its end.
TEST(LossyDecoderPolicy, AnMp3FrameThatDoesNotDecodePlaysToItsEnd) {
    reference();
    auto mp3 = readFile(path(kFixtures[3]));
    const std::string side("\x00\x00\x0f\xff\x00\x69\x00\x00\x00\x01\xf1\x20\x0d\x20\x00\x00\x00\x00\x00\x01\xa4\x00\x00\x00"
                           "\x00\x00\x00\x34\x80\x00\x00\x00",
                           32);
    mp3.replace(4, side.size(), side); // after the header of a frame without CRC
    const auto file = writeFile("undecodable-frame.mp3", mp3);
    std::vector<int32_t> expected;
    EXPECT_NO_THROW(expected = decodeAll(*openDecoder(file)));
    EXPECT_EQ(expected.size() / kChannels, 133632U) << "as mpg123 played";
    const auto out = testutil::tempDir() / "lossy-undecodable.raw";
    CaptureOptions options;
    options.file = out;
    options.accepts = [](const DeviceFormat& f) { return f.type == SampleType::Int32; };
    {
        PlaybackEngine engine(Settings{}, [&](const Settings&) { return createCaptureOutput(options); });
        engine.openAndPlay(file);
        engine.waitIdle();
        ASSERT_TRUE(engine.waitForState(PlayState::Stopped, std::chrono::seconds(30)));
        const auto snapshot = engine.snapshot();
        ASSERT_FALSE(snapshot.error) << snapshot.errorDetail;
        EXPECT_EQ(snapshot.total, expected.size() / kChannels);
    }
    EXPECT_EQ(std::filesystem::file_size(out) / 4, expected.size());
    std::filesystem::remove(out);
}

TEST(LossyDecoderPolicy, AnUndecodableAacPacketDoesNotEndTheTrack) {
    reference();
    auto m4a = readFile(path(kFixtures[0]));
    const size_t stts = m4a.find("stts"), stsz = m4a.find("stsz"), stco = m4a.find("stco");
    ASSERT_NE(stts, std::string::npos);
    ASSERT_NE(stsz, std::string::npos);
    ASSERT_NE(stco, std::string::npos);
    constexpr size_t kPacket = 40;
    size_t at = be32At(m4a, stco + 12);
    for (size_t s = 0; s < kPacket; s++) at += be32At(m4a, stsz + 16 + s * 4);
    const size_t size = be32At(m4a, stsz + 16 + kPacket * 4);
    m4a.replace(at, size, std::string(size, char(0)));
    const auto damaged = writeFile("undecodable-packet.m4a", m4a);
    constexpr size_t kPacketSamples = size_t(1024) * kChannels;
    {
        const auto whole = decodeAll(*openDecoder(path(kFixtures[0])));
        const auto decoder = openDecoder(damaged);
        const auto played = decodeAll(*decoder);
        ASSERT_EQ(played.size(), whole.size()) << "what follows keeps its place";
        const auto starts = decoder->damage();
        ASSERT_EQ(starts.size(), 1u);
        const auto first = ptrdiff_t(starts[0] * kChannels), packet = ptrdiff_t(1024) * kChannels;
        EXPECT_TRUE(std::equal(played.begin(), played.begin() + first, whole.begin()));
        EXPECT_TRUE(std::all_of(played.begin() + first, played.begin() + first + packet, [](int32_t s) { return s == 0; }));
        EXPECT_TRUE(std::equal(played.begin() + first + 2 * packet, played.end(), whole.begin() + first + 2 * packet));
        decoder->seek(starts[0]);
        EXPECT_EQ(decoder->damage(), starts) << "played again, it is told once";
        auto emptied = readFile(path(kFixtures[0]));
        emptied.replace(stsz + 16 + kPacket * 4, 4, be32(0));
        const auto unread = openDecoder(writeFile("empty-packet.m4a", emptied));
        EXPECT_EQ(decodeAll(*unread).size(), whole.size());
        ASSERT_FALSE(unread->damage().empty());
        EXPECT_EQ(unread->damage().front(), starts.front());
    }
    for (size_t e = 0; e < be32At(m4a, stts + 8); e++) m4a.replace(stts + 16 + e * 8, 4, be32(1U << 24));
    const auto file = writeFile("undecodable-long-packet.m4a", m4a);
    size_t played = 0;
    try {
        played = decodeAll(*openDecoder(file)).size();
    } catch (const Error&) {
    }
    EXPECT_LE(played, reference().size() + 3 * kPacketSamples);
}

TEST(LossyDecoderPolicy, ADamagedAacPacketAtEitherEndOrOfAnotherLayoutIsSilence) {
    for (const char* name : {"aac-22k-mono.m4a", "aac-six.m4a"}) {
        const auto fixture = testutil::tempDir() / name;
        testutil::copyFixture(name, fixture);
        const auto whole = decodeAll(*openDecoder(fixture));
        const auto original = readFile(fixture);
        const size_t stsz = original.find("stsz"), stco = original.find("stco");
        ASSERT_NE(stsz, std::string::npos);
        ASSERT_NE(stco, std::string::npos);
        const size_t packets = be32At(original, stsz + 12);
        for (const size_t damaged : {size_t(0), size_t(5), packets - 1}) {
            for (const char fill : {'\0', 'U', '\xFF'}) {
                auto m4a = original;
                size_t at = be32At(m4a, stco + 12);
                for (size_t s = 0; s < damaged; s++) at += be32At(m4a, stsz + 16 + s * 4);
                const size_t size = be32At(m4a, stsz + 16 + damaged * 4);
                m4a.replace(at, size, std::string(size, fill));
                SCOPED_TRACE(std::string(name) + " packet " + std::to_string(damaged) + " of " + std::to_string(int(fill)));
                const auto decoder = openDecoder(writeFile("damaged-end.m4a", m4a));
                EXPECT_EQ(decodeAll(*decoder).size(), whole.size());
                EXPECT_EQ(decoder->damage().size(), 1u);
            }
        }
    }
}

TEST(LossyDecoderPolicy, AnAacFileWithoutAWholePacketAtItsStartOpensAndPlaysFromTheFirstOne) {
    for (const size_t damaged : {size_t(70), SIZE_MAX}) {
        const auto original = readFile(path(kFixtures[0]));
        const size_t stsz = original.find("stsz"), stco = original.find("stco");
        ASSERT_NE(stsz, std::string::npos);
        ASSERT_NE(stco, std::string::npos);
        auto m4a = original;
        size_t size = 0;
        for (size_t s = 0; s < std::min<size_t>(damaged, be32At(m4a, stsz + 12)); s++) size += be32At(m4a, stsz + 16 + s * 4);
        m4a.replace(be32At(m4a, stco + 12), size, std::string(size, '\0'));
        const auto whole = decodeAll(*openDecoder(path(kFixtures[0])));
        const auto decoder = openDecoder(writeFile("damaged-start.m4a", m4a));
        const auto played = decodeAll(*decoder);
        ASSERT_EQ(played.size(), whole.size());
        EXPECT_EQ(decoder->damage(), std::vector<uint64_t>{0});
        const size_t sound = std::min(played.size(), damaged == SIZE_MAX ? SIZE_MAX : (damaged + 1) * 1024 * kChannels);
        EXPECT_TRUE(std::equal(played.begin() + ptrdiff_t(sound), played.end(), whole.begin() + ptrdiff_t(sound)));
        EXPECT_TRUE(std::all_of(played.begin(), played.begin() + ptrdiff_t(sound / 2), [](int32_t s) { return s == 0; }));
    }
}

TEST(LossyDecoderPolicy, AMalformedMp4TagStopsNoDecoder) {
    reference();
    const auto original = path(kFixtures[0]);
    auto m4a = readFile(original);
    const size_t moov = movieBox(m4a);
    const size_t udta = m4a.find("udta", moov), meta = m4a.find("meta", udta), ilst = m4a.find("ilst", meta);
    ASSERT_NE(ilst, std::string::npos);
    const std::string data = "data" + be32(1) + be32(0) + " ";
    const std::string genre = be32(uint32_t(8 + 4 + data.size())) + "gnre" + be32(uint32_t(4 + data.size())) + data;
    m4a.insert(ilst - 4 + be32At(m4a, ilst - 4), genre);
    for (const size_t box : {moov, udta, meta, ilst}) grow(m4a, box, int64_t(genre.size()));
    const auto file = writeFile("genre.m4a", m4a);
    expectSameSound(file, original);
    EXPECT_EQ(probeAacInfo(file), probeAacInfo(original));
}

// A music video's picture track comes first; its sound plays.
TEST(LossyDecoderPolicy, AMusicVideoPlaysItsSound) {
    reference();
    const auto original = path(kFixtures[0]);
    auto mp4 = readFile(original);
    const size_t moov = movieBox(mp4);
    const size_t trak = mp4.find("trak", moov);
    ASSERT_NE(trak, std::string::npos);
    // A copy of the sound track as a picture track: its own track ID, a video handler and a visual sample entry of a
    // codec no decoder knows.
    std::string video = mp4.substr(trak - 4, be32At(mp4, trak - 4));
    const size_t tkhd = video.find("tkhd");
    ASSERT_EQ(video[tkhd + 4], '\0') << "a version 0 track header";
    video.replace(tkhd + 16, 4, be32(2)); // after the version, flags and two times
    video.replace(video.find("soun"), 4, "vide");
    const std::string visual = std::string(16, '\0') + std::string("\0\x10\0\x10", 4) + be32(0x480000) + be32(0x480000) +
                               be32(0) + std::string("\0\1", 2) + std::string(32, '\0') + std::string("\0\x18\xFF\xFF", 4);
    const std::string entry =
        be32(uint32_t(16 + visual.size())) + "zzzz" + std::string(6, '\0') + std::string("\0\1", 2) + visual;
    const std::string stsd = be32(uint32_t(16 + entry.size())) + "stsd" + be32(0) + be32(1) + entry;
    const size_t oldStsd = video.find("stsd") - 4;
    const int64_t change = int64_t(stsd.size()) - int64_t(be32At(video, oldStsd));
    video.replace(oldStsd, be32At(video, oldStsd), stsd);
    for (const char* box : {"trak", "mdia", "minf", "stbl"}) grow(video, video.find(box), change);
    mp4.insert(trak - 4, video);
    grow(mp4, moov, int64_t(video.size()));
    const auto file = writeFile("video.mp4", mp4);
    expectSameSound(file, original);
    EXPECT_EQ(probeAacInfo(file), probeAacInfo(original));
}
