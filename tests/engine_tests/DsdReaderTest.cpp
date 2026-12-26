// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Common/AudioTypes.h"
#include "Engine/decode/IDecoder.h"
#include "DsdFixture.h"
#include "TestUtil.h"

using namespace camel::audio;

namespace {

using namespace dsdfixture;

std::filesystem::path fixture(const std::filesystem::path& name, const Bytes& bytes) {
    const auto path = testutil::tempDir() / name;
    writeFile(path, bytes);
    return path;
}

std::unique_ptr<IDecoder> open(const std::filesystem::path& path) {
    return openDecoder(path);
}

Bytes read(IDecoder& d, size_t frames) {
    std::vector<int32_t> samples(frames * d.info().channels);
    samples.resize(d.read(samples.data(), frames) * d.info().channels);
    return {samples.begin(), samples.end()};
}

Bytes readAll(IDecoder& d) {
    Bytes out;
    for (Bytes chunk; !(chunk = read(d, 1000)).empty();) out.insert(out.end(), chunk.begin(), chunk.end());
    return out;
}

void expectSeeks(IDecoder& r, const Bytes& raw) {
    const uint32_t ch = r.info().channels;
    const uint64_t frames = r.info().totalFrames;
    for (const uint64_t at :
         {uint64_t(0), uint64_t(1), uint64_t(kBlock - 1), uint64_t(kBlock), uint64_t(kBlock + 17), frames / 2, frames - 3}) {
        r.seek(at);
        const Bytes got = read(r, 64);
        ASSERT_EQ(got.size(), std::min<uint64_t>(64, frames - at) * ch) << "seek " << at;
        EXPECT_TRUE(std::equal(got.begin(), got.end(), raw.begin() + ptrdiff_t(at * ch))) << "seek " << at;
    }
    EXPECT_THROW(r.seek(frames + 1), Error);
}

ErrorCode errorOf(const std::function<void()>& f) {
    try {
        f();
    } catch (const Error& e) {
        return e.code();
    }
    ADD_FAILURE() << "no error";
    return ErrorCode::Other;
}

} // namespace

TEST(DsdReaderTest, DsfBlockInterleavedLsbFirstMatchesRawWithoutPadding) {
    const Bytes raw = rawDsd(3 * kBlock + 1000, 2);
    auto r = open(fixture("dsd-dsf64.dsf", dsf(raw, {})));
    EXPECT_EQ(r->info().channels, 2u);
    EXPECT_EQ(r->info().sampleRate, kDsd64 / 8);
    EXPECT_EQ(r->info().totalFrames, 3 * kBlock + 1000);
    EXPECT_EQ(r->info().bitsPerSample, 1u);
    EXPECT_TRUE(readAll(*r) == raw);
    expectSeeks(*r, raw);
}

TEST(DsdReaderTest, DsfMsbFirstEightBitFile) {
    const Bytes raw = rawDsd(kBlock + 77, 2, 2);
    auto r = open(fixture("dsd-dsf-msb.dsf", dsf(raw, {.bitsPerSample = 8})));
    EXPECT_TRUE(readAll(*r) == raw);
}

TEST(DsdReaderTest, DsfValidBitCountDropsPartialFinalByte) {
    const Bytes raw = rawDsd(kBlock + 10, 2, 3);
    auto r = open(fixture("dsd-dsf-validbits.dsf", dsf(raw, {.sampleCountAdjust = -3})));
    EXPECT_EQ(r->info().totalFrames, kBlock + 9);
    EXPECT_TRUE(readAll(*r) == Bytes(raw.begin(), raw.end() - 2));
}

TEST(DsdReaderTest, DsfMonoAndDsd256) {
    const Bytes raw = rawDsd(2 * kBlock + 5, 1, 4);
    auto r = open(fixture("dsd-dsf256-mono.dsf", dsf(raw, {.channels = 1, .rate = 4 * kDsd64, .id3 = false})));
    EXPECT_EQ(r->info().channels, 1u);
    EXPECT_EQ(r->info().sampleRate, 4 * kDsd64 / 8);
    EXPECT_TRUE(readAll(*r) == raw);
}

TEST(DsdReaderTest, DffByteInterleavedMatchesRaw) {
    const Bytes raw = rawDsd(3 * kBlock + 333, 2, 5);
    auto r = open(fixture("dsd-dff128.dff", dff(raw, 2, 2 * kDsd64, false)));
    EXPECT_EQ(r->info().sampleRate, 2 * kDsd64 / 8);
    EXPECT_EQ(r->info().totalFrames, 3 * kBlock + 333);
    EXPECT_TRUE(readAll(*r) == raw);
    expectSeeks(*r, raw);
}

TEST(DsdReaderTest, DffOddSizedSoundChunkIsPadded) {
    const Bytes raw = rawDsd(kBlock + 1, 1, 6);
    auto r = open(fixture("dsd-dff-odd.dff", dff(raw, 1, kDsd64, false)));
    EXPECT_EQ(r->info().totalFrames, kBlock + 1);
    EXPECT_TRUE(readAll(*r) == raw);
}

TEST(DsdReaderTest, DstIsRefused) {
    Bytes sound, frte;
    putBe<uint32_t>(frte, 0);
    putBe<uint16_t>(frte, 75);
    putChunk(sound, "FRTE", frte);
    const auto path = fixture("dsd-dst.dff", dff(sound, 2, kDsd64, true));
    EXPECT_EQ(errorOf([&] { open(path); }), ErrorCode::UnsupportedStream);
}

TEST(DsdReaderTest, TruncatedFilesFail) {
    for (const auto& [name, bytes] :
         {std::pair{std::string("dsd-trunc.dsf"), dsf(rawDsd(4 * kBlock, 2, 10), {.id3 = false})},
          std::pair{std::string("dsd-trunc.dff"), dff(rawDsd(4 * kBlock, 2, 10), 2, kDsd64, false)}}) {
        const auto path = fixture(name, Bytes(bytes.begin(), bytes.begin() + ptrdiff_t(bytes.size() * 3 / 5)));
        EXPECT_EQ(errorOf([&] {
                      auto r = open(path);
                      readAll(*r);
                  }),
                  ErrorCode::DecodeFailed)
            << name;
    }
}

TEST(DsdReaderTest, RefusesAMissingFileAndOpensUnicodePaths) {
    EXPECT_EQ(errorOf([] { open(testutil::tempDir() / "dsd-missing.dsf"); }), ErrorCode::FileOpen);
    const Bytes raw = rawDsd(100, 2, 11);
    auto r = open(fixture(std::filesystem::path(u8"dsd-音樂.dsf"), dsf(raw, {})));
    EXPECT_TRUE(readAll(*r) == raw);
}

// Local real DSF files (testdata/, not in Git), compared with an independent block de-interleave of the file bytes.
TEST(DsdReaderTest, RealDsfMatchesIndependentParse) {
    std::filesystem::path testdata;
    for (auto d = std::filesystem::current_path(); !d.empty() && d != d.root_path(); d = d.parent_path())
        if (std::filesystem::exists(d / "testdata")) {
            testdata = d / "testdata";
            break;
        }
    if (testdata.empty()) GTEST_SKIP() << "testdata/ not present";
    int compared = 0;
    for (const auto& entry : std::filesystem::directory_iterator(testdata)) {
        if (entry.path().extension() != ".dsf") continue;
        std::ifstream in(entry.path(), std::ios::binary);
        Bytes header(92);
        in.read(reinterpret_cast<char*>(header.data()), std::streamsize(header.size()));
        const auto le = [&](size_t at, size_t n) {
            uint64_t v = 0;
            for (size_t i = 0; i < n; i++) v |= uint64_t(header[at + i]) << (8 * i);
            return v;
        };
        const auto channels = uint32_t(le(52, 4));
        const bool lsbFirst = le(60, 4) == 1;
        const uint64_t frames = le(64, 8) / 8;
        auto r = open(entry.path());
        ASSERT_EQ(r->info().channels, channels);
        ASSERT_EQ(r->info().sampleRate, uint32_t(le(56, 4)) / 8);
        ASSERT_EQ(r->info().totalFrames, frames) << entry.path();
        Bytes group(kBlock * channels), expected(kBlock * channels);
        for (uint64_t at = 0; at < frames; at += kBlock) {
            in.read(reinterpret_cast<char*>(group.data()), std::streamsize(group.size()));
            const auto n = size_t(std::min<uint64_t>(kBlock, frames - at));
            for (size_t i = 0; i < n; i++)
                for (uint32_t c = 0; c < channels; c++) {
                    const uint8_t b = group[c * kBlock + i];
                    expected[i * channels + c] = lsbFirst ? reversed(b) : b;
                }
            const Bytes got = read(*r, n);
            ASSERT_EQ(got.size(), n * channels);
            ASSERT_TRUE(std::equal(got.begin(), got.end(), expected.begin())) << entry.path() << " frame " << at;
        }
        EXPECT_TRUE(read(*r, 1).empty());
        compared++;
    }
    if (!compared) GTEST_SKIP() << "no DSF samples in testdata/";
}
