// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#if defined(_WIN32)
#include <windows.h>
#endif
// windows.h comes first
#include <gtest/gtest.h>

#include <fstream>
#include <random>
#include <sstream>
#include <thread>

#include <nlohmann/json.hpp>

#include "Engine/decode/FlacStreamInfo.h"
#include "Engine/FormatRule.h"
#include "Engine/SamplePacker.h"
#include "Common/settings/Settings.h"
#include "TestUtil.h"

using namespace camel;
using namespace camel::audio;

TEST(SamplePacker, RoundTripEveryLayoutAndDepth) {
    std::mt19937 rng(std::random_device{}()); // any samples round-trip
    for (SampleType t : {SampleType::Int16, SampleType::Int24, SampleType::Int24In32, SampleType::Int32}) {
        for (uint32_t bits : {16u, 24u}) {
            if (!canCarryBitPerfect(t, bits)) continue;
            std::vector<int32_t> in(1000);
            const int64_t lo = -(int64_t(1) << (bits - 1)), hi = (int64_t(1) << (bits - 1)) - 1;
            std::uniform_int_distribution<int64_t> d(lo, hi);
            for (auto& v : in) v = int32_t(d(rng));
            in[0] = int32_t(lo);
            in[1] = int32_t(hi);
            std::vector<uint8_t> packed(in.size() * bytesPerSample(t));
            packSamples(in.data(), in.size(), bits, t, packed.data());
            std::vector<int32_t> out(in.size());
            unpackSamples(packed.data(), in.size(), bits, t, out.data());
            EXPECT_EQ(in, out) << sampleTypeName(t) << " / " << bits << " bit";
        }
    }
}

TEST(SamplePacker, ZeroPaddingLayout) {
    const int32_t v = 0x123456; // 24-bit sample
    uint8_t b[4];
    packSamples(&v, 1, 24, SampleType::Int24In32, b);
    EXPECT_EQ(b[0], 0x00); // low 8 bits padded with zero, value MSB-aligned
    EXPECT_EQ(b[1], 0x56);
    EXPECT_EQ(b[3], 0x12);
    const int32_t s = -2; // 16-bit into 24 packed
    packSamples(&s, 1, 16, SampleType::Int24, b);
    EXPECT_EQ(b[0], 0x00);
    EXPECT_EQ(b[1], 0xFE);
    EXPECT_EQ(b[2], 0xFF);
    EXPECT_FALSE(canCarryBitPerfect(SampleType::Int16, 24));
    EXPECT_FALSE(canCarryBitPerfect(SampleType::Float32, 16));
}

// Device capability tables measured in docs/Plan.md §15.2.
TEST(FormatRule, PicksSmallestContainerTheDeviceTakes) {
    auto only = [](std::initializer_list<SampleType> list) {
        std::vector<SampleType> types(list);
        return [types](const DeviceFormat& f) { return std::find(types.begin(), types.end(), f.type) != types.end(); };
    };
    SourceInfo s16{44100, 2, 16}, s24{96000, 2, 24};
    auto daveUsbAudio2 = only({SampleType::Int32});
    auto daveChord = only({SampleType::Int16, SampleType::Int24, SampleType::Int32});
    auto cirrus = only({SampleType::Int16, SampleType::Int24In32, SampleType::Int32});
    auto type = [](const SourceInfo& s, std::optional<SampleType> fixed, const auto& device) {
        const auto plan = negotiateOutput(s, false, fixed, false, device);
        return plan ? std::optional(plan->format.type) : std::nullopt;
    };
    EXPECT_EQ(type(s16, std::nullopt, daveUsbAudio2), SampleType::Int32);
    EXPECT_EQ(type(s24, std::nullopt, daveChord), SampleType::Int24);
    EXPECT_EQ(type(s24, std::nullopt, cirrus), SampleType::Int24In32);
    EXPECT_EQ(type(s16, std::nullopt, cirrus), SampleType::Int16);
    EXPECT_EQ(type(s16, SampleType::Int32, cirrus), SampleType::Int32); // fixed in settings
    EXPECT_FALSE(type(s24, SampleType::Int16, cirrus));                 // would truncate without conversion
    const auto mono = negotiateOutput(SourceInfo{44100, 1, 16}, false, std::nullopt, false, cirrus);
    ASSERT_TRUE(mono);
    EXPECT_EQ(mono->format, (DeviceFormat{44100, 2, SampleType::Int16}));
    EXPECT_TRUE(mono->duplicate);
    EXPECT_EQ(mono->state, PipelineState::BitPerfect); // duplicated bit for bit
    const auto floatOnly = negotiateOutput(s24, false, std::nullopt, false, only({SampleType::Float32}));
    ASSERT_TRUE(floatOnly);
    EXPECT_TRUE(floatOnly->widen);
    EXPECT_EQ(floatOnly->state, PipelineState::LosslessConversion);
}

// docs/Plan.md §5.3: the source rate, then with conversion the lowest same-family rate at or above it, the lowest
// other-family rate at or above it, then the highest rate the device takes.
TEST(FormatRule, ConversionFollowsTheRateOrder) {
    auto rates = [](std::initializer_list<uint32_t> list) {
        std::vector<uint32_t> supported(list);
        return [supported](const DeviceFormat& f) {
            return f.type == SampleType::Int24 && std::find(supported.begin(), supported.end(), f.sampleRate) != supported.end();
        };
    };
    auto rate = [](uint32_t source, const auto& device) {
        const auto plan = negotiateOutput(SourceInfo{source, 2, 24}, false, std::nullopt, true, device);
        return plan ? plan->format.sampleRate : 0u;
    };
    EXPECT_EQ(rate(44100, rates({44100, 48000})), 44100u);
    EXPECT_EQ(rate(44100, rates({48000, 96000, 88200})), 88200u);
    EXPECT_EQ(rate(44100, rates({96000, 48000})), 48000u);
    EXPECT_EQ(rate(96000, rates({44100, 192000, 176400})), 192000u);
    EXPECT_EQ(rate(192000, rates({44100, 48000, 96000})), 96000u);
    EXPECT_EQ(rate(768000, rates({44100, 384000})), 384000u);
    EXPECT_FALSE(negotiateOutput(SourceInfo{44100, 2, 24}, false, std::nullopt, false, rates({48000})));
    const auto plan = negotiateOutput(SourceInfo{44100, 2, 24}, false, std::nullopt, true, rates({48000}));
    ASSERT_TRUE(plan);
    EXPECT_TRUE(plan->resample);
    EXPECT_EQ(plan->state, PipelineState::Processed);
}

// An output's highest PCM rate (docs/Plan.md §6): above it, the highest rate of the source's family at or below it,
// resampled without "convert when unsupported".
TEST(FormatRule, AHighestRateTakesTheTopRateOfTheSourcesFamily) {
    EXPECT_EQ(limitedRate(352800, 192000), 176400u);
    EXPECT_EQ(limitedRate(705600, 192000), 176400u);
    EXPECT_EQ(limitedRate(384000, 192000), 192000u);
    EXPECT_EQ(limitedRate(768000, 192000), 192000u);
    EXPECT_EQ(limitedRate(192000, 176400), 96000u);
    EXPECT_EQ(limitedRate(96000, 44100), 44100u); // no 48 kHz rate fits
    EXPECT_EQ(limitedRate(96000, 192000), 96000u);
    EXPECT_EQ(limitedRate(352800, 0), 352800u);

    const auto upTo = [](uint32_t highest) {
        return [highest](const DeviceFormat& f) { return f.type == SampleType::Int24 && f.sampleRate <= highest; };
    };
    const auto plan = negotiateOutput(SourceInfo{352800, 2, 24}, false, std::nullopt, false, upTo(192000), 0, 192000);
    ASSERT_TRUE(plan);
    EXPECT_EQ(plan->format, (DeviceFormat{176400, 2, SampleType::Int24}));
    EXPECT_TRUE(plan->resample);
    EXPECT_EQ(plan->state, PipelineState::Processed);
    // Below the limit nothing changes; a device refusing the family's rate needs "convert when unsupported".
    const auto under = negotiateOutput(SourceInfo{96000, 2, 24}, false, std::nullopt, false, upTo(192000), 0, 192000);
    ASSERT_TRUE(under);
    EXPECT_EQ(under->state, PipelineState::BitPerfect);
    const auto only192 = [](const DeviceFormat& f) { return f.type == SampleType::Int24 && f.sampleRate == 192000; };
    EXPECT_FALSE(negotiateOutput(SourceInfo{352800, 2, 24}, false, std::nullopt, false, only192, 0, 192000));
    const auto other = negotiateOutput(SourceInfo{352800, 2, 24}, false, std::nullopt, true, only192, 0, 192000);
    ASSERT_TRUE(other);
    EXPECT_EQ(other->format.sampleRate, 192000u);
}

TEST(FormatRule, DownmixAndBitReductionNeedConversion) {
    auto anyRate = [](std::initializer_list<SampleType> list) {
        std::vector<SampleType> types(list);
        return [types](const DeviceFormat& f) { return std::find(types.begin(), types.end(), f.type) != types.end(); };
    };
    const SourceInfo surround{48000, 6, 24}, hiRes{96000, 2, 24};
    EXPECT_FALSE(negotiateOutput(surround, false, std::nullopt, false, anyRate({SampleType::Int24})));
    const auto downmix = negotiateOutput(surround, false, std::nullopt, true, anyRate({SampleType::Int24}));
    ASSERT_TRUE(downmix);
    EXPECT_EQ(downmix->format, (DeviceFormat{48000, 2, SampleType::Int24}));
    EXPECT_TRUE(downmix->downmix);
    EXPECT_EQ(downmix->state, PipelineState::Processed);
    EXPECT_FALSE(negotiateOutput(SourceInfo{48000, 9, 24}, false, std::nullopt, true, anyRate({SampleType::Int24})));

    EXPECT_FALSE(negotiateOutput(hiRes, false, std::nullopt, false, anyRate({SampleType::Int16})));
    const auto reduced = negotiateOutput(hiRes, false, std::nullopt, true, anyRate({SampleType::Int16}));
    ASSERT_TRUE(reduced);
    EXPECT_TRUE(reduced->reduce);
    EXPECT_EQ(reduced->state, PipelineState::Processed);
    // A wider container or float32 is still preferred over dropping bits.
    const auto widened = negotiateOutput(hiRes, false, std::nullopt, true, anyRate({SampleType::Int16, SampleType::Float32}));
    ASSERT_TRUE(widened);
    EXPECT_EQ(widened->format.type, SampleType::Float32);

    const auto lossy = negotiateOutput(hiRes, true, std::nullopt, false, anyRate({SampleType::Int24}));
    ASSERT_TRUE(lossy);
    EXPECT_EQ(lossy->state, PipelineState::LossySource);
}

TEST(Settings, JsonRoundTrip) {
    Settings s;
    s.backend = Backend::Ks;
    s.decoderByFormat[AudioFormat::Flac] = DecoderKind::Symphonia;
    s.wasapi.eventDriven = false;
    s.wasapi.sampleType = SampleType::Int24In32;
    s.asio.driverClsid = "{ABC}";
    s.asio.bufferSize = 512;
    s.ks.mode = KsMode::Standard;
    s.ks.packetCount = 6;
    s.wasapi.maxSampleRate = 192000;
    s.wasapi.maxDsdRate = 64;
    s.asio.maxDsdRate = 128;
    s.ks.maxSampleRate = 96000;
    s.network.maxSampleRate = 384000;
    s.network.maxDsdRate = 256;
    s.lastFile = L"D:\\音樂\\測試.flac";
    Settings t = fromJson(toJson(s));
    EXPECT_EQ(t.backend, Backend::Ks);
    EXPECT_EQ(decoderFor(t.decoderByFormat, AudioFormat::Flac), DecoderKind::Symphonia);
    EXPECT_EQ(t.wasapi, s.wasapi);
    EXPECT_EQ(t.asio, s.asio);
    EXPECT_EQ(t.ks, s.ks);
    EXPECT_EQ(t.network, s.network);
    EXPECT_EQ(t.lastFile, s.lastFile);
    // Only the listed rates are kept; anything else follows the device.
    auto odd = nlohmann::json::parse(toJson(s));
    odd["wasapi"]["maxSampleRate"] = 100000;
    odd["wasapi"]["maxDsdRate"] = 512;
    const Settings u = fromJson(odd.dump());
    EXPECT_EQ(u.wasapi.maxSampleRate, 0u);
    EXPECT_EQ(u.wasapi.maxDsdRate, 0u);
}

// Numbers out of their range keep their defaults, through the one reader every number takes. One too large for a
// double never reaches it: the JSON parser refuses the file.
TEST(Settings, NumbersOutOfRangeKeepTheirDefaults) {
    const auto schema = R"({"schema":)" + std::to_string(Settings::kSchemaVersion);
    const auto read = fromJson(schema + R"(,
        "volume":{"mode":"software","db":-81},
        "replayGain":{"preamp":100,"noValuePreamp":-100},
        "crossfade":{"seconds":60},
        "eq":{"bands":[{"type":"peaking","frequency":0.5,"gain":-99,"q":0}]}})");
    EXPECT_EQ(read.volume.db, 0.0);
    EXPECT_EQ(read.replayGain.preampDb, 0.0);
    EXPECT_EQ(read.replayGain.noValuePreampDb, 0.0);
    EXPECT_EQ(read.crossfade.seconds, 3.0);
    ASSERT_EQ(read.eq.bands.size(), 1u);
    EXPECT_EQ(read.eq.bands[0].frequencyHz, 1000.0);
    EXPECT_EQ(read.eq.bands[0].gainDb, 0.0);
    EXPECT_EQ(read.eq.bands[0].q, 0.71);
    EXPECT_THROW(fromJson(schema + R"(,"volume":{"db":-1e999}})"), nlohmann::json::out_of_range);
}

TEST(Settings, CorruptFileFallsBackToDefaults) {
    auto p = testutil::tempDir() / L"settings-corrupt.json";
    {
        std::ofstream o(p, std::ios::binary);
        o << "{ not json";
    }
    Settings s = loadSettings(p);
    EXPECT_EQ(s.backend, newSettings().backend);
    EXPECT_FALSE(std::filesystem::exists(p)); // moved aside as .bad
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(p).concat(L".bad")));
    std::filesystem::remove(std::filesystem::path(p).concat(L".bad"));
}

// A settings.json held open by a backup program, or refused by its permissions, is not a first run: it is tried again
// for a moment and then reported, and never replaced by the defaults.
TEST(Settings, AFileThatCannotBeOpenedIsNotTakenForMissing) {
    const auto p = testutil::tempDir() / L"settings-held.json";
    const auto lastGood = std::filesystem::path(p).concat(L".last-good");
    const auto bad = std::filesystem::path(p).concat(L".bad");
    for (const auto& f : {p, lastGood, bad}) std::filesystem::remove(f);
    Settings saved;
    saved.backend = Backend::Asio;
    saveSettings(saved, p);
#if defined(_WIN32)
    const auto hold = [&] { return CreateFileW(p.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr); };
#else
    const auto refuse = [&](std::filesystem::perm_options change) {
        std::filesystem::permissions(p, std::filesystem::perms::owner_read, change);
    };
#endif
    auto recovery = SettingsRecovery::Reset;
    {
#if defined(_WIN32)
        const HANDLE held = hold();
        ASSERT_NE(held, INVALID_HANDLE_VALUE);
#else
        refuse(std::filesystem::perm_options::remove);
#endif
        EXPECT_THROW(openSettings(p, recovery), SettingsUnavailableError);
        EXPECT_THROW(loadSettings(p), SettingsUnavailableError);
#if defined(_WIN32)
        CloseHandle(held);
#else
        refuse(std::filesystem::perm_options::add);
#endif
    }
    EXPECT_FALSE(std::filesystem::exists(bad));
    EXPECT_EQ(loadSettings(p).backend, Backend::Asio) << "the file is as it was";

#if defined(_WIN32)
    const HANDLE held = hold();
    ASSERT_NE(held, INVALID_HANDLE_VALUE);
    std::jthread release([held] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CloseHandle(held);
    });
#else
    refuse(std::filesystem::perm_options::remove);
    std::jthread release([&refuse] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        refuse(std::filesystem::perm_options::add);
    });
#endif
    EXPECT_EQ(openSettings(p, recovery).backend, Backend::Asio) << "a moment's hold is waited for";
    EXPECT_EQ(recovery, SettingsRecovery::None);
    release.join();
    for (const auto& f : {p, lastGood, bad}) std::filesystem::remove(f);
}

// A file that opens but cannot be read, under another program's lock, is not corrupt: it is left as it is, as a file
// that cannot be opened is.
#if defined(_WIN32)
TEST(Settings, AFileThatCannotBeReadIsNotTakenForCorrupt) {
    const auto p = testutil::tempDir() / L"settings-locked.json";
    const auto lastGood = std::filesystem::path(p).concat(L".last-good");
    const auto bad = std::filesystem::path(p).concat(L".bad");
    for (const auto& f : {p, lastGood, bad}) std::filesystem::remove(f);
    Settings saved;
    saved.backend = Backend::Asio;
    saveSettings(saved, p);
    {
        const HANDLE locked = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                          nullptr, OPEN_EXISTING, 0, nullptr);
        ASSERT_NE(locked, INVALID_HANDLE_VALUE);
        OVERLAPPED whole{};
        ASSERT_TRUE(LockFileEx(locked, LOCKFILE_EXCLUSIVE_LOCK, 0, MAXDWORD, MAXDWORD, &whole));
        auto recovery = SettingsRecovery::None;
        EXPECT_THROW(openSettings(p, recovery), SettingsUnavailableError);
        EXPECT_THROW(loadSettings(p), SettingsUnavailableError);
        CloseHandle(locked);
    }
    EXPECT_FALSE(std::filesystem::exists(bad));
    EXPECT_EQ(loadSettings(p).backend, Backend::Asio) << "the file is as it was";
    for (const auto& f : {p, lastGood, bad}) std::filesystem::remove(f);
}
#endif

TEST(Settings, OpeningKeepsALastGoodCopyThatReplacesACorruptFile) {
    const auto p = testutil::tempDir() / L"settings-open.json";
    const auto lastGood = std::filesystem::path(p).concat(L".last-good");
    const auto bad = std::filesystem::path(p).concat(L".bad");
    for (const auto& f : {p, lastGood, bad}) std::filesystem::remove(f);
    Settings saved;
    saved.backend = Backend::Asio;
    saveSettings(saved, p);
    auto recovery = SettingsRecovery::Reset;
    EXPECT_EQ(openSettings(p, recovery).backend, Backend::Asio);
    EXPECT_EQ(recovery, SettingsRecovery::None);
    EXPECT_TRUE(std::filesystem::exists(lastGood));

    std::ofstream(p, std::ios::binary | std::ios::trunc) << "{ not json";
    EXPECT_EQ(openSettings(p, recovery).backend, Backend::Asio);
    EXPECT_EQ(recovery, SettingsRecovery::RestoredLastGood);
    EXPECT_TRUE(std::filesystem::exists(bad));
    EXPECT_EQ(loadSettings(p).backend, Backend::Asio) << "the restored copy is written back";

    std::ofstream(p, std::ios::binary | std::ios::trunc) << "{ not json";
    std::ofstream(lastGood, std::ios::binary | std::ios::trunc) << "[]";
    EXPECT_EQ(openSettings(p, recovery).backend, newSettings().backend);
    EXPECT_EQ(recovery, SettingsRecovery::Reset);

    std::filesystem::remove(p);
    std::ofstream(lastGood, std::ios::binary | std::ios::trunc) << R"({"schema":3,"backend":"asio"})";
    EXPECT_EQ(openSettings(p, recovery).backend, newSettings().backend) << "a missing file is not a damaged one";
    EXPECT_EQ(recovery, SettingsRecovery::None);
    for (const auto& f : {p, lastGood, bad}) std::filesystem::remove(f);
}

// An older version refuses settings a newer one wrote, so the file as the older version left it is kept for going back.
TEST(Settings, AnUpgradeKeepsTheOlderFile) {
    const auto p = testutil::tempDir() / L"settings-upgrade.json";
    const auto copy = std::filesystem::path(p).concat(L".v4.bak");
    const auto lastGood = std::filesystem::path(p).concat(L".last-good");
    for (const auto& f : {p, copy, lastGood}) std::filesystem::remove(f);
    const std::string older = R"({"schema":4,"backend":"asio"})";
    std::ofstream(p, std::ios::binary | std::ios::trunc) << older;
    EXPECT_EQ(readSettingsForTool(p).backend, Backend::Asio);
    EXPECT_FALSE(std::filesystem::exists(copy)) << "a tool changes nothing";
    auto recovery = SettingsRecovery::Reset;
    EXPECT_EQ(openSettings(p, recovery).backend, Backend::Asio);
    ASSERT_TRUE(std::filesystem::exists(copy));
    std::stringstream kept;
    kept << std::ifstream(copy, std::ios::binary).rdbuf();
    EXPECT_EQ(kept.str(), older);
    EXPECT_EQ(nlohmann::json::parse(std::ifstream(p))["schema"], Settings::kSchemaVersion);

    std::filesystem::remove(copy);
    EXPECT_EQ(openSettings(p, recovery).backend, Backend::Asio);
    EXPECT_FALSE(std::filesystem::exists(copy)) << "a current file is not copied";
    for (const auto& f : {p, copy, lastGood}) std::filesystem::remove(f);
}

TEST(Settings, ANewerSchemaIsNeitherReadNorMovedAside) {
    const auto p = testutil::tempDir() / L"settings-newer.json";
    std::filesystem::remove(std::filesystem::path(p).concat(L".bad"));
    std::ofstream(p, std::ios::binary | std::ios::trunc) << R"({"schema":99,"backend":"asio"})";
    auto recovery = SettingsRecovery::None;
    EXPECT_THROW(loadSettings(p), NewerSettingsError);
    EXPECT_THROW(openSettings(p, recovery), NewerSettingsError);
    EXPECT_TRUE(std::filesystem::exists(p));
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(p).concat(L".bad")));
    std::filesystem::remove(p);
}

TEST(FlacStreamInfo, ReadsGeneratedFile) {
    SourceInfo si;
    ASSERT_TRUE(readFlacStreamInfo(testutil::testFile("24-96k"), si));
    EXPECT_EQ(si.sampleRate, 96000u);
    EXPECT_EQ(si.channels, 2u);
    EXPECT_EQ(si.bitsPerSample, 24u);
    EXPECT_EQ(si.totalFrames, 192000u);
    EXPECT_TRUE(si.md5.has_value());
    ASSERT_TRUE(readFlacStreamInfo(testutil::testFile("no-md5"), si));
    EXPECT_FALSE(si.md5.has_value());
}
