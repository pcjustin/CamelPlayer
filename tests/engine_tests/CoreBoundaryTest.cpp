// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <set>
#include <thread>
#include <vector>
#include <fstream>
#include <limits>
#include <numeric>
#include <string>
#include <tuple>

#include "Engine/decode/FlacStreamInfo.h"
#include "Engine/FormatRule.h"
#include "Engine/SamplePacker.h"
#if defined(_WIN32)
#include "OutputBridge/WaveFormat.h"
#endif
#include "Engine/verify/FlacMd5.h"
#include "Common/settings/EqText.h"
#include "Common/settings/Settings.h"
#include "Common/util/Md5.h"
#if defined(_WIN32)
#include "Common/platform/win/WideText.h"
#endif
#include <nlohmann/json.hpp>
#include "TestUtil.h"

using namespace camel;
using namespace camel::audio;

namespace {

#if !defined(_WIN32)
// RegisterHotKey's codes, which the settings keep on every system.
constexpr uint32_t MOD_ALT = 1, MOD_SHIFT = 4, MOD_WIN = 8, VK_LEFT = 0x25, VK_RIGHT = 0x27, VK_DOWN = 0x28;
#endif

std::filesystem::path caseFile(const char* suffix) {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    return testutil::tempDir() / (std::string(info->test_suite_name()) + "-" + info->name() + suffix);
}

void writeBytes(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    ASSERT_TRUE(out.good());
}

std::vector<uint8_t> streamInfo() {
    std::ifstream in(testutil::testFile("24-96k"), std::ios::binary);
    std::vector<uint8_t> bytes(42);
    in.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size()));
    return bytes;
}

// DSD is named by its multiple of 44.1 kHz or of 48 kHz, whichever family its rate is in: 3.072 MHz is DSD64 too.
TEST(AudioTypes, DsdIsNamedByTheMultipleOfItsOwnFamily) {
    EXPECT_EQ(describe({352800, 2, SampleType::Dsd8}), "DSD64 / DSD native");
    EXPECT_EQ(describe({1411200, 2, SampleType::Dsd8}), "DSD256 / DSD native");
    EXPECT_EQ(describe({384000, 2, SampleType::Dsd8}), "DSD64 / DSD native");
    EXPECT_EQ(describe({768000, 2, SampleType::Dsd8}), "DSD128 / DSD native");
}

TEST(AudioTypes, DescriptionsPreserveRateAndContainer) {
    EXPECT_EQ(describe({96000, 2, SampleType::Int24In32}), "96 kHz / 24-in-32");
    EXPECT_EQ(describe({44100, 2, SampleType::Int16}), "44.1 kHz / 16");
    EXPECT_EQ(describe({48000, 2, SampleType::Float32}), "48 kHz / 32 float");
    EXPECT_DOUBLE_EQ(framesToSeconds(44100, 44100), 1.0);
    EXPECT_DOUBLE_EQ(framesToSeconds(123, 0), 0.0);
    EXPECT_EQ(secondsToFrames(-1, 48000), 0u);
    EXPECT_EQ(secondsToFrames(0.5, 44100), 22050u);
    EXPECT_EQ(secondsToFrames(0.51 / 48000, 48000), 1u);
}

TEST(AudioTypes, ErrorRetainsCategoryAndDetail) {
    const Error error(ErrorCode::DeviceLost, "device unplugged");
    EXPECT_EQ(error.code(), ErrorCode::DeviceLost);
    EXPECT_STREQ(error.what(), "device unplugged");
    for (auto code : {ErrorCode::FileOpen, ErrorCode::UnsupportedStream, ErrorCode::DecodeFailed, ErrorCode::SeekFailed,
                      ErrorCode::DeviceNotFound, ErrorCode::DeviceInUse, ErrorCode::DeviceLost, ErrorCode::FormatNotSupported,
                      ErrorCode::DriverError, ErrorCode::Other})
        EXPECT_STRNE(errorCodeName(code), "?");
}

TEST(AudioTypes, InvalidTimeValuesDoNotOverflowFrameCount) {
    EXPECT_EQ(secondsToFrames(std::numeric_limits<double>::quiet_NaN(), 48000), 0u);
    EXPECT_EQ(secondsToFrames(std::numeric_limits<double>::infinity(), 48000), 0u);
    EXPECT_EQ(secondsToFrames(1, 0), 0u);
    EXPECT_EQ(secondsToFrames(std::numeric_limits<double>::max(), 48000), std::numeric_limits<uint64_t>::max());
}

TEST(SamplePackerBoundary, RejectsInvalidDepthsAndFloatingPointCandidates) {
    for (auto type : {SampleType::Int16, SampleType::Int24, SampleType::Int24In32, SampleType::Int32, SampleType::Float32}) {
        for (auto bits : {0u, 8u, 20u, 32u, 33u}) EXPECT_FALSE(canCarryBitPerfect(type, bits)) << bits;
        EXPECT_FALSE(canCarryBitPerfect(type, validBits(type) + 1));
    }
    EXPECT_TRUE(bitPerfectCandidates(0).empty());
    EXPECT_TRUE(bitPerfectCandidates(33).empty());
    EXPECT_EQ(bitPerfectCandidates(24), (std::vector{SampleType::Int24, SampleType::Int24In32, SampleType::Int32}));
}

TEST(SamplePackerBoundary, KnownLittleEndianBytesAndSignedExtremes) {
    const std::array<int32_t, 5> pcm{0, 1, -1, -32768, 32767};
    const std::array<uint8_t, 10> expected{0, 0, 1, 0, 255, 255, 0, 128, 255, 127};
    std::array<uint8_t, 12> bytes;
    bytes.fill(0xA5);
    packSamples(pcm.data(), pcm.size(), 16, SampleType::Int16, bytes.data() + 1);
    EXPECT_TRUE(std::equal(expected.begin(), expected.end(), bytes.begin() + 1));
    EXPECT_EQ(bytes.front(), 0xA5);
    EXPECT_EQ(bytes.back(), 0xA5);
    std::array<int32_t, 5> decoded{};
    unpackSamples(expected.data(), decoded.size(), 16, SampleType::Int16, decoded.data());
    EXPECT_EQ(decoded, pcm);
    const std::array<uint8_t, 15> expected24{0, 0, 0, 0, 1, 0, 0, 255, 255, 0, 0, 128, 0, 255, 127};
    std::array<uint8_t, 15> packed24{};
    packSamples(pcm.data(), pcm.size(), 16, SampleType::Int24, packed24.data());
    EXPECT_EQ(packed24, expected24);
}

TEST(SamplePackerBoundary, ZeroCountDoesNotAccessNullPointers) {
    for (auto type : {SampleType::Int16, SampleType::Int24, SampleType::Int24In32, SampleType::Int32}) {
        EXPECT_NO_THROW(packSamples(nullptr, 0, 16, type, nullptr));
        EXPECT_NO_THROW(unpackSamples(nullptr, 0, 16, type, nullptr));
    }
}

TEST(FormatRuleBoundary, InvalidSourceNeverProbesDevice) {
    int probes = 0;
    auto supports = [&](const DeviceFormat&) {
        ++probes;
        return true;
    };
    for (const auto& source : {SourceInfo{0, 2, 16}, SourceInfo{48000, 0, 16}, SourceInfo{48000, 6, 24}, SourceInfo{48000, 2, 0},
                               SourceInfo{48000, 2, 33}})
        EXPECT_FALSE(negotiateOutput(source, false, std::nullopt, false, supports));
    EXPECT_FALSE(negotiateOutput(SourceInfo{48000, 9, 24}, false, std::nullopt, true, supports));
    EXPECT_EQ(probes, 0);
}

TEST(FormatRuleBoundary, PreservesRateAndStopsAtFirstSupportedContainer) {
    std::vector<SampleType> probes;
    auto plan = negotiateOutput({88200, 2, 16}, false, std::nullopt, false, [&](const DeviceFormat& candidate) {
        EXPECT_EQ(candidate.sampleRate, 88200u);
        EXPECT_EQ(candidate.channels, 2u);
        probes.push_back(candidate.type);
        return candidate.type == SampleType::Int24;
    });
    ASSERT_TRUE(plan);
    EXPECT_EQ(plan->format.type, SampleType::Int24);
    EXPECT_EQ(probes, (std::vector{SampleType::Int16, SampleType::Int24}));
    const auto widened = negotiateOutput({48000, 2, 16}, false, SampleType::Float32, false, [](const auto&) { return true; });
    ASSERT_TRUE(widened);
    EXPECT_TRUE(widened->widen);
}

#if defined(_WIN32)
TEST(WaveFormat, IntegerAndFloatingPointLayouts) {
    for (auto type : {SampleType::Int16, SampleType::Int24, SampleType::Int24In32, SampleType::Int32, SampleType::Float32}) {
        const auto wave = makeWaveFormat({96000, 2, type});
        EXPECT_EQ(wave.Format.wFormatTag, WAVE_FORMAT_EXTENSIBLE);
        EXPECT_EQ(wave.Format.nChannels, 2);
        EXPECT_EQ(wave.Format.nSamplesPerSec, 96000u);
        EXPECT_EQ(wave.Format.nBlockAlign, 2 * bytesPerSample(type));
        EXPECT_EQ(wave.Format.nAvgBytesPerSec, 96000 * 2 * bytesPerSample(type));
        EXPECT_EQ(wave.Format.wBitsPerSample, 8 * bytesPerSample(type));
        EXPECT_EQ(wave.Samples.wValidBitsPerSample, validBits(type));
        EXPECT_EQ(wave.Format.cbSize, 22);
        EXPECT_EQ(wave.dwChannelMask, SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT);
        EXPECT_TRUE(IsEqualGUID(wave.SubFormat,
                                type == SampleType::Float32 ? KSDATAFORMAT_SUBTYPE_IEEE_FLOAT : KSDATAFORMAT_SUBTYPE_PCM));
    }
}
#endif

TEST(SettingsBoundary, UnknownIdsDoNotOverwriteOutputs) {
    Backend backend = Backend::Ks;
    EXPECT_FALSE(backendFromId("WASAPI", backend));
    EXPECT_EQ(backend, Backend::Ks);
    DecoderKind decoder = DecoderKind::DrFlac;
    EXPECT_FALSE(decoderFromId("unknown", decoder));
    EXPECT_EQ(decoder, DecoderKind::DrFlac);
    EXPECT_FALSE(sampleTypeFromId("invalid"));
    for (auto type : {SampleType::Int16, SampleType::Int24, SampleType::Int24In32, SampleType::Int32, SampleType::Float32})
        EXPECT_EQ(sampleTypeFromId(sampleTypeId(type)), type);
    for (auto value : {Backend::Wasapi, Backend::Asio, Backend::Ks}) {
        EXPECT_TRUE(backendFromId(backendId(value), backend));
        EXPECT_EQ(backend, value);
    }
}

TEST(SettingsBoundary, WrongTypesAndUnknownEnumsUseDefaults) {
    const auto settings = fromJson(R"({"schema":4,"backend":"other","decoder":5,"language":false,"lastFile":[],
        "wasapi":{"device":1,"eventDriven":"yes","period":"other","customPeriodMs":[],"sampleType":"other"},
        "asio":{"bufferSize":"512","outLeft":null,"outRight":true},"ks":{"mode":"other","packetCount":"4"}})");
    EXPECT_EQ(toJson(settings), toJson(Settings{}));
}

DecoderByFormat flacChoice(DecoderKind decoder) {
    DecoderByFormat choices;
    choices[AudioFormat::Flac] = decoder;
    return choices;
}

TEST(SettingsMigration, GlobalDecoderChoiceBecomesTheFlacChoiceAndNewSettingsUseSndfile) {
    for (const int schema : {1, 2})
        for (const auto decoder : audio::decodersFor(AudioFormat::Flac)) {
            const auto json =
                R"({"schema":)" + std::to_string(schema) + R"(,"backend":"ks","decoder":")" + audio::decoderId(decoder) + R"("})";
            const auto migrated = fromJson(json);
            EXPECT_EQ(migrated.backend, Backend::Ks);
            EXPECT_EQ(migrated.decoderByFormat, flacChoice(decoder));
            const auto saved = toJson(migrated);
            EXPECT_NE(saved.find(R"("schema": )" + std::to_string(Settings::kSchemaVersion)), std::string::npos);
            EXPECT_EQ(saved.find(R"("decoder")"), std::string::npos);
        }

    EXPECT_EQ(Settings{}.decoderByFormat, DecoderByFormat{});
    EXPECT_EQ(decoderFor(Settings{}.decoderByFormat, AudioFormat::Flac), DecoderKind::Sndfile);
    EXPECT_EQ(fromJson(R"({"schema":2})").decoderByFormat, DecoderByFormat{});
    EXPECT_EQ(fromJson(R"({"schema":3,"decoder":"drflac"})").decoderByFormat, DecoderByFormat{});
}

TEST(SettingsBoundary, RegistryDefaultsFollowThePlan) {
    const DecoderByFormat none;
    EXPECT_EQ(decoderFor(none, AudioFormat::Flac), DecoderKind::Sndfile);
    EXPECT_EQ(decoderFor(none, AudioFormat::Alac), DecoderKind::Symphonia);
    EXPECT_EQ(decoderFor(none, AudioFormat::Wav), DecoderKind::Sndfile);
    EXPECT_EQ(decoderFor(none, AudioFormat::Aiff), DecoderKind::Sndfile);
    for (const auto format : kAllFormats) {
        const auto decoders = decodersFor(format);
        if (decoders.empty()) continue;
        EXPECT_TRUE(supports(format, defaultDecoder(format))) << formatName(format);
    }
    EXPECT_EQ(decoderFor(none, AudioFormat::Aac), DecoderKind::Symphonia);
    EXPECT_EQ(decoderFor(none, AudioFormat::Mp3), DecoderKind::Mpg123);
    EXPECT_EQ(decoderFor(none, AudioFormat::Dsd), DecoderKind::DsdNexus);
    EXPECT_EQ(decodersFor(AudioFormat::Dsd).size(), 2u);
}

TEST(SettingsBoundary, ConversionIsOnByDefaultWithHighQualityResampling) {
    EXPECT_TRUE(Settings{}.convertWhenUnsupported);
    EXPECT_EQ(Settings{}.resampleQuality, ResampleQuality::High);
    Settings settings;
    settings.convertWhenUnsupported = false;
    for (const auto quality : {ResampleQuality::Quick, ResampleQuality::High, ResampleQuality::VeryHigh}) {
        settings.resampleQuality = quality;
        const auto back = fromJson(toJson(settings));
        EXPECT_FALSE(back.convertWhenUnsupported);
        EXPECT_EQ(back.resampleQuality, quality);
    }
    const auto invalid = fromJson(R"({"convertUnsupported":"no","resampleQuality":"best"})");
    EXPECT_TRUE(invalid.convertWhenUnsupported);
    EXPECT_EQ(invalid.resampleQuality, ResampleQuality::High);
}

// The old key was written while conversion was off by default; it is ignored so that conversion starts on once.
TEST(SettingsMigration, ConversionTurnsOnOnceForEarlierSettings) {
    EXPECT_TRUE(fromJson(R"({"schema":3,"convertWhenUnsupported":false})").convertWhenUnsupported);
    EXPECT_FALSE(fromJson(R"({"schema":3,"convertWhenUnsupported":true,"convertUnsupported":false})").convertWhenUnsupported);
}

// AAC and MP3 decode to 24-bit; the 16-bit choice of earlier versions is dropped when settings are saved again.
TEST(SettingsMigration, TheLossyOutputDepthChoiceIsDropped) {
    const auto json = toJson(fromJson(R"({"schema":3,"pcmBitsByFormat":{"aac":16,"mp3":16}})"));
    EXPECT_EQ(json.find("pcmBitsByFormat"), std::string::npos) << json;
}

TEST(SettingsBoundary, DecoderChoicesKeepOnlyIntegratedPairs) {
    const auto settings = fromJson(R"({"schema":3,"decoderByFormat":{"flac":"symphonia","alac":"ffmpeg",
        "ogg":"ffmpeg","mp3":"sndfile","wav":"drflac","aiff":7}})");
    auto expected = flacChoice(DecoderKind::Symphonia);
    EXPECT_EQ(settings.decoderByFormat, expected);
    EXPECT_EQ(fromJson(R"({"schema":3,"decoderByFormat":{"flac":"mpg123"}})").decoderByFormat, DecoderByFormat{});
    EXPECT_EQ(fromJson(R"({"schema":3,"decoderByFormat":["flac"]})").decoderByFormat, DecoderByFormat{});
    // MP3, AAC and ADPCM play with one decoder each: a choice made when there were others plays with it.
    const std::tuple<const char*, const char*, DecoderKind> alone[] = {
        {"mp3", "ffmpeg", DecoderKind::Mpg123},    {"mp3", "symphonia", DecoderKind::Mpg123},
        {"mp3", "drmp3", DecoderKind::Mpg123},     {"mp3", "minimp3", DecoderKind::Mpg123},
        {"aac", "ffmpeg", DecoderKind::Symphonia}, {"adpcm", "ffmpeg", DecoderKind::Sndfile},
        {"adpcm", "drwav", DecoderKind::Sndfile}};
    for (const auto& [format, decoder, kept] : alone) {
        const auto chosen =
            fromJson(std::string(R"({"schema":3,"decoderByFormat":{")") + format + R"(":")" + decoder + R"("}})").decoderByFormat;
        AudioFormat parsed{};
        ASSERT_TRUE(formatFromId(format, parsed));
        EXPECT_EQ(decoderFor(chosen, parsed), kept) << format << " " << decoder;
    }
}

TEST(SettingsMigration, RejectsFutureSchemaVersions) {
    EXPECT_THROW(fromJson(R"({"schema":99})"), std::invalid_argument);
    EXPECT_THROW(fromJson(R"({"schema":"2"})"), std::invalid_argument);
}

TEST(SettingsMigration, LoadingV1PersistsTheMigratedSchema) {
    const auto file = caseFile(".json");
    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << R"({"schema":1,"decoder":"drflac"})";
    }
    const auto settings = loadSettings(file);
    EXPECT_EQ(decoderFor(settings.decoderByFormat, AudioFormat::Flac), DecoderKind::DrFlac);
    std::ifstream in(file, std::ios::binary);
    std::stringstream contents;
    contents << in.rdbuf();
    in.close();
    EXPECT_NE(contents.str().find(R"("schema": )" + std::to_string(Settings::kSchemaVersion)), std::string::npos);
    EXPECT_NE(contents.str().find(R"("flac": "drflac")"), std::string::npos);
    std::filesystem::remove(file);
}

TEST(SettingsBoundary, HotkeysDefaultToAltAndRoundTripWithInvalidOnesIgnored) {
    const HotkeySettings defaults;
#if defined(__APPLE__)
    EXPECT_EQ(defaults.playPause, (Hotkey{MOD_ALT | MOD_WIN, VK_DOWN}));
    EXPECT_EQ(defaults.previous, (Hotkey{MOD_ALT | MOD_WIN, VK_LEFT}));
    EXPECT_EQ(defaults.next, (Hotkey{MOD_ALT | MOD_WIN, VK_RIGHT}));
#else
    EXPECT_EQ(defaults.playPause, (Hotkey{MOD_ALT, VK_HOME}));
    EXPECT_EQ(defaults.previous, (Hotkey{MOD_ALT, VK_PRIOR}));
    EXPECT_EQ(defaults.next, (Hotkey{MOD_ALT, VK_NEXT}));
#endif
    Settings settings;
    settings.hotkeys.playPause = {MOD_WIN | MOD_SHIFT, 'P'};
    settings.hotkeys.next = {};
    const auto back = fromJson(toJson(settings));
    EXPECT_EQ(back.hotkeys, settings.hotkeys);
    const auto invalid = fromJson(R"({"hotkeys":{"playPause":[99,32],"previous":"Ctrl+Left","next":[2,300]}})");
    EXPECT_EQ(invalid.hotkeys, defaults);
    settings.closeAction = CloseAction::Exit;
    EXPECT_EQ(resetPlayback(settings).hotkeys, settings.hotkeys);
    EXPECT_EQ(resetInterface(settings).hotkeys, defaults);
}

TEST(SettingsBoundary, ResettingOneGroupKeepsTheOther) {
    Settings settings;
    settings.backend = Backend::Asio;
    settings.asio.driverClsid = "{DAVE}";
    settings.asio.bufferSize = 2048;
    settings.wasapi.deviceId = "endpoint";
    settings.convertWhenUnsupported = false;
    settings.decoderByFormat[AudioFormat::Flac] = DecoderKind::DrFlac;
    settings.language = "zh-TW";
    settings.closeAction = CloseAction::Exit;
    settings.trayNoticeShown = settings.firstRunDone = true;
    settings.artistPictures = OnlineLookup::Allowed;
    settings.folderTree = true;
    settings.trackColumns = {5, 1, 1};
    settings.folderPlaysOn = true;
    settings.lastFile = L"C:\\music\\a.flac";

    const auto playback = resetPlayback(settings);
    EXPECT_EQ(playback.backend, newSettings().backend);
    EXPECT_EQ(playback.asio, AsioSettings{});
    EXPECT_EQ(playback.wasapi, WasapiSettings{});
    EXPECT_TRUE(playback.convertWhenUnsupported);
    EXPECT_FALSE(playback.decoderByFormat[AudioFormat::Flac]);
    EXPECT_EQ(playback.language, "zh-TW");
    EXPECT_EQ(playback.closeAction, CloseAction::Exit);
    EXPECT_TRUE(playback.trayNoticeShown && playback.firstRunDone);
    EXPECT_EQ(playback.artistPictures, OnlineLookup::Allowed);
    EXPECT_TRUE(playback.folderTree);
    EXPECT_EQ(playback.trackColumns, settings.trackColumns);
    EXPECT_FALSE(playback.folderPlaysOn);
    EXPECT_EQ(playback.lastFile, settings.lastFile);

    const auto ui = resetInterface(settings);
    EXPECT_EQ(ui.language, "");
    EXPECT_EQ(ui.closeAction, CloseAction::Tray);
    EXPECT_FALSE(ui.trayNoticeShown || ui.firstRunDone);
    EXPECT_EQ(ui.artistPictures, OnlineLookup::Ask);
    EXPECT_FALSE(ui.folderTree);
    EXPECT_EQ(ui.trackColumns, TrackColumns{});
    EXPECT_EQ(ui.backend, Backend::Asio);
    EXPECT_EQ(ui.asio, settings.asio);
    EXPECT_FALSE(ui.convertWhenUnsupported);
    EXPECT_TRUE(ui.folderPlaysOn);
}

TEST(SettingsBoundary, TheFirstRunGuideIsDueUntilFinishedOrSkipped) {
    EXPECT_FALSE(Settings{}.firstRunDone);
    Settings settings;
    settings.firstRunDone = true;
    EXPECT_TRUE(fromJson(toJson(settings)).firstRunDone);
    EXPECT_FALSE(fromJson(R"({"firstRunDone":"yes"})").firstRunDone);
}

TEST(SettingsBoundary, OnlineArtistPicturesAreAskedAboutUntilAnswered) {
    EXPECT_EQ(Settings{}.artistPictures, OnlineLookup::Ask);
    Settings settings;
    for (const auto answer : {OnlineLookup::Allowed, OnlineLookup::Refused}) {
        settings.artistPictures = answer;
        EXPECT_EQ(fromJson(toJson(settings)).artistPictures, answer);
    }
    EXPECT_EQ(fromJson(R"({"artistPictures":"maybe"})").artistPictures, OnlineLookup::Ask);
}

TEST(SettingsBoundary, TheFolderTreeIsOffUntilTurnedOn) {
    EXPECT_FALSE(Settings{}.folderTree);
    Settings settings;
    settings.folderTree = true;
    EXPECT_TRUE(fromJson(toJson(settings)).folderTree);
}

TEST(SettingsBoundary, AFolderTrackPlaysOnlyItsFolderUntilTurnedOn) {
    EXPECT_FALSE(Settings{}.folderPlaysOn);
    Settings settings;
    settings.folderPlaysOn = true;
    EXPECT_TRUE(fromJson(toJson(settings)).folderPlaysOn);
    EXPECT_FALSE(fromJson(R"({"folderPlaysOn":"yes"})").folderPlaysOn);
}

TEST(SettingsBoundary, TrackColumnsAreThreeTwoTwoUntilDraggedAndRefuseNonsense) {
    EXPECT_EQ(Settings{}.trackColumns, (TrackColumns{3, 2, 2}));
    Settings settings;
    settings.trackColumns = {512.5, 180, 240};
    EXPECT_EQ(fromJson(toJson(settings)).trackColumns, settings.trackColumns);
    for (const auto* text : {R"({"trackColumns":[1,2]})", R"({"trackColumns":[1,0,2]})", R"({"trackColumns":[1,-2,2]})",
                             R"({"trackColumns":"3:2:2"})", R"({"trackColumns":[1,"2",2]})"})
        EXPECT_EQ(fromJson(text).trackColumns, TrackColumns{}) << text;
}

// A data folder named by CAMELPLAYER_DATA is used however long its name; past 260 characters it was passed over for the
// user's own folder, and a measurement then ran on the user's library.
#if defined(_WIN32)
TEST(SettingsBoundary, ALongDataFolderNameIsUsed) {
    std::wstring folder = L"\\\\?\\" + (testutil::tempDir() / L"long-data").wstring();
    while (folder.size() < 300) folder += L"\\a-folder-name-long-enough";
    ASSERT_TRUE(SetEnvironmentVariableW(L"CAMELPLAYER_DATA", folder.c_str()));
    const auto used = dataDirectory();
    SetEnvironmentVariableW(L"CAMELPLAYER_DATA", nullptr);
    EXPECT_EQ(used.wstring(), folder);
    std::error_code ec;
    std::filesystem::remove_all(L"\\\\?\\" + (testutil::tempDir() / L"long-data").wstring(), ec);
}
#endif

// A tool reads the settings beside a player that may be running: it never rewrites an old schema nor puts a file it
// cannot read aside, and without a data folder there is no settings file, not one in the working directory.
TEST(SettingsBoundary, AToolReadsTheSettingsWithoutWritingThem) {
    const auto dir = testutil::tempDir() / "tool-settings";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto old = dir / "old.json";
    const std::string oldText = R"({"schema":1,"volume":{"db":-6}})";
    std::ofstream(old, std::ios::binary) << oldText;
    const auto corrupt = dir / "corrupt.json";
    std::ofstream(corrupt, std::ios::binary) << "{ not json";
    EXPECT_EQ(readSettingsForTool(old).volume.db, -6.0);
    std::ifstream in(old, std::ios::binary);
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(in), {}), oldText);
    readSettingsForTool(corrupt);
    EXPECT_TRUE(std::filesystem::exists(corrupt));
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(corrupt).concat(L".bad")));

#if defined(_WIN32)
    ASSERT_TRUE(SetEnvironmentVariableW(L"CAMELPLAYER_DATA", L"C:\\camel|player-cannot-be-made"));
    const auto path = settingsPath();
    SetEnvironmentVariableW(L"CAMELPLAYER_DATA", nullptr);
#else
    ASSERT_EQ(setenv("CAMELPLAYER_DATA", (old / "cannot-be-made").c_str(), 1), 0);
    const auto path = settingsPath();
    unsetenv("CAMELPLAYER_DATA");
#endif
    EXPECT_TRUE(path.empty()) << path.string();
}

// Every setting belongs to a reset group or is kept on purpose: the waveform's hours go with Reset interface, the scan
// speed with Reset playback, and the update a user skipped stays through both (the owner's choice, 2026-11-11).
TEST(SettingsBoundary, EverySettingIsInAResetGroupOrKeptOnPurpose) {
    const std::set<std::string> interfaceGroup{
        "language",         "closeAction",    "theme",        "trayNoticeShown", "firstRunDone", "hotkeys",
        "checkUpdates",     "artistPictures", "folderTree",   "folderGrid",      "artistGrid",   "composerGrid",
        "nowPlayingLyrics", "waveform",       "trackColumns", "window",          "discord",      "startWithWindowsAsked",
        "libraryOrder"};
    const std::set<std::string> playbackGroup{"backend",
                                              "wasapi",
                                              "asio",
                                              "ks",
                                              "network",
                                              "airplay",
                                              "hqplayer",
                                              "coreaudio",
                                              "airplayGroup",
                                              "airplayLevels",
                                              "outputs",
                                              "parameters",
                                              "decoderByFormat",
                                              "convertUnsupported",
                                              "convertDsdWhenUnsupported",
                                              "resampleQuality",
                                              "autoplay",
                                              "folderPlaysOn",
                                              "eq",
                                              "convolution",
                                              "crossfeed",
                                              "dspOrder",
                                              "mono",
                                              "volume",
                                              "replayGain",
                                              "crossfade",
                                              "shuffle",
                                              "repeat",
                                              "scanSpeed",
                                              "followedDefault",
                                              "adoptOutputSets"};
    // A computer's role, the CamelPlayer it controls, whether others may control it and its name stay through both
    // resets.
    const std::set<std::string> kept{"schema",     "skippedVersion", "lastFile",     "role",
                                     "controlled", "followedZone",   "allowControl", "ownName"};
    std::vector<std::string> unlisted;
    const auto file = nlohmann::json::parse(toJson(Settings{}));
    for (const auto& item : file.items())
        if (const auto& key = item.key(); !interfaceGroup.contains(key) && !playbackGroup.contains(key) && !kept.contains(key))
            unlisted.push_back(key);
    EXPECT_TRUE(unlisted.empty()) << "in no group: " << nlohmann::json(unlisted).dump();

    const Settings defaults;
    Settings changed;
    changed.waveform.anyTime = !defaults.waveform.anyTime;
    changed.waveform.fromMinute = defaults.waveform.fromMinute + 30;
    changed.waveform.toMinute = defaults.waveform.toMinute + 30;
    changed.scanSpeed = ScanSpeed::High;
    changed.skippedVersion = "0.9.9";
    const auto afterInterface = resetInterface(changed);
    EXPECT_EQ(afterInterface.waveform, defaults.waveform);
    EXPECT_EQ(afterInterface.scanSpeed, changed.scanSpeed);
    EXPECT_EQ(afterInterface.skippedVersion, "0.9.9");
    const auto afterPlayback = resetPlayback(changed);
    EXPECT_EQ(afterPlayback.scanSpeed, defaults.scanSpeed);
    EXPECT_EQ(afterPlayback.waveform, changed.waveform);
    EXPECT_EQ(afterPlayback.skippedVersion, "0.9.9");
}

TEST(SettingsBoundary, TheRoleAndControlByOtherComputersAreReadBackAndKeptThroughResets) {
    const Settings defaults;
    EXPECT_EQ(defaults.role, Role::Play);
    EXPECT_FALSE(defaults.allowControl);
    EXPECT_TRUE(defaults.ownName.empty());
    Settings settings;
    settings.role = Role::Control;
    settings.controlled = {"a1b2", "Study PC", "192.168.0.20", 9441};
    settings.allowControl = true;
    settings.ownName = "Living room";
    settings.startWithWindowsAsked = true;
    const auto read = fromJson(toJson(settings));
    EXPECT_EQ(read.role, Role::Control);
    EXPECT_EQ(read.controlled, settings.controlled);
    EXPECT_TRUE(read.allowControl);
    EXPECT_EQ(read.ownName, "Living room");
    EXPECT_TRUE(read.startWithWindowsAsked);
    EXPECT_EQ(fromJson(R"({"controlled":{"port":70000}})").controlled.port, 9440);
    EXPECT_EQ(fromJson(R"({"role":"remote"})").role, Role::Play);

    for (const auto& reset : {resetPlayback(settings), resetInterface(settings)}) {
        EXPECT_EQ(reset.role, Role::Control);
        EXPECT_EQ(reset.controlled, settings.controlled);
        EXPECT_TRUE(reset.allowControl);
        EXPECT_EQ(reset.ownName, "Living room");
    }
    EXPECT_FALSE(resetInterface(settings).startWithWindowsAsked);
}

// A Control point keeps its own interface, hotkeys, Discord and role, and shows the Server's settings for the rest.
TEST(SettingsBoundary, ComputerSettingsAreCopiedAndTheServersAreLeft) {
    Settings own;
    own.language = "zh-TW";
    own.theme = Theme::Black;
    own.hotkeys.playPause = {2, 'P'};
    own.discord.enabled = true;
    own.role = Role::Control;
    own.controlled.id = "server";
    own.ownName = "Study PC";
    own.autoplay = false;
    Settings server;
    server.allowControl = true;
    server.backend = Backend::Asio;
    copyComputerSettings(own, server);
    EXPECT_EQ(server.language, "zh-TW");
    EXPECT_EQ(server.theme, Theme::Black);
    EXPECT_EQ(server.hotkeys.playPause, own.hotkeys.playPause);
    EXPECT_TRUE(server.discord.enabled);
    EXPECT_EQ(server.role, Role::Control);
    EXPECT_EQ(server.controlled.id, "server");
    EXPECT_EQ(server.ownName, "Study PC");
    EXPECT_TRUE(server.autoplay);
    EXPECT_TRUE(server.allowControl);
    EXPECT_EQ(server.backend, Backend::Asio);
}

TEST(SettingsBoundary, TheEqIsOffWithFiveFlatBandsAndKeepsItsPresetsThroughAPlaybackReset) {
    const Settings defaults;
    EXPECT_FALSE(defaults.eq.enabled);
    ASSERT_EQ(defaults.eq.bands.size(), 5u);
    EXPECT_EQ(defaults.eq.bands.front().kind, EqKind::LowShelf);
    EXPECT_EQ(defaults.eq.bands.back().kind, EqKind::HighShelf);
    for (const auto& band : defaults.eq.bands) EXPECT_EQ(band.gainDb, 0.0);

    Settings settings;
    settings.eq.enabled = true;
    // More bands than the UI offers: the Engine and the settings take any number.
    for (int i = 0; i < 12; ++i)
        settings.eq.bands.push_back({EqKind::Notch, EqChannels::Right, 12, 50.0 + i, -3.5, 8.0, i % 2 == 0});
    settings.eq.bands.push_back({EqKind::HighPass, EqChannels::Left, 36, 25.0, 0.0, 0.71, true});
    settings.eq.preset = "HD 800";
    settings.eq.presets = {{"HD 800", settings.eq.bands}, {"Flat", defaultEqBands()}};
    const auto read = fromJson(toJson(settings));
    EXPECT_EQ(read.eq, settings.eq);

    const auto reset = resetPlayback(settings);
    EXPECT_FALSE(reset.eq.enabled);
    EXPECT_EQ(reset.eq.bands, defaultEqBands());
    EXPECT_EQ(reset.eq.presets, settings.eq.presets);
}

TEST(SettingsBoundary, UnreadableEqBandsAreDroppedAndAMissingListKeepsTheDefaults) {
    const auto read = fromJson(R"({"eq":{"enabled":true,"bands":[
        {"type":"peaking","frequency":250,"gain":-4,"q":2},
        {"type":"wobble","frequency":1000},
        {"type":"lowPass","frequency":12000,"slope":7},
        "nonsense"]}})");
    EXPECT_TRUE(read.eq.enabled);
    ASSERT_EQ(read.eq.bands.size(), 2u);
    EXPECT_EQ(read.eq.bands[0].gainDb, -4.0);
    EXPECT_EQ(read.eq.bands[1].slope, 12u); // a slope off the 6 dB steps falls back to 12
    EXPECT_EQ(fromJson(R"({"eq":{"enabled":true}})").eq.bands, defaultEqBands());
}

// A band whose type or channels are not text is dropped or read as all channels, as an unreadable band is; the rest of
// the settings file stays good.
TEST(SettingsBoundary, AnEqBandOfTheWrongTypeIsDroppedNotTheSettings) {
    const auto read = fromJson(R"({"volume":{"db":-12.5},"eq":{"enabled":true,"bands":[
        {"type":3,"frequency":250},
        {"type":"peaking","frequency":500,"gain":2,"channels":null},
        {"type":"peaking","frequency":1000,"gain":-3,"channels":7}]}})");
    EXPECT_EQ(read.volume.db, -12.5);
    EXPECT_TRUE(read.eq.enabled);
    ASSERT_EQ(read.eq.bands.size(), 2u);
    EXPECT_EQ(read.eq.bands[0].frequencyHz, 500.0);
    EXPECT_EQ(read.eq.bands[0].channels, EqChannels::All);
    EXPECT_EQ(read.eq.bands[1].channels, EqChannels::All);
}

// A shared endpoint mixes at its own rate, which can be below the 44.1 and 48 kHz families: with conversion the stream
// is resampled to it; without, only the source rate is tried, as before.
TEST(FormatRuleBoundary, ConversionReachesAnEndpointThatMixesBelow44100) {
    for (const uint32_t mix : {32000u, 16000u, 22050u, 8000u}) {
        const auto supports = [mix](const DeviceFormat& f) {
            return f.sampleRate == mix && f.channels == 2 && f.type == SampleType::Float32;
        };
        const auto plan = negotiateOutput(SourceInfo{44100, 2, 16}, false, SampleType::Float32, true, supports);
        ASSERT_TRUE(plan) << mix;
        EXPECT_EQ(plan->format.sampleRate, mix);
        EXPECT_TRUE(plan->resample);
        EXPECT_FALSE(negotiateOutput(SourceInfo{44100, 2, 16}, false, SampleType::Float32, false, supports)) << mix;
    }
}

TEST(EqText, ReadsAutoEqAndEqualizerApoFilters) {
    const auto bands = parseEqualizerApo("Preamp: -6.2 dB\r\n"
                                         "Filter 1: ON LSC Fc 105 Hz Gain 6.0 dB Q 0.70\r\n"
                                         "Filter 2: ON PK Fc 2650 Hz Gain -3.4 dB Q 1.41\n"
                                         "# a comment\n"
                                         "Channel: R\n"
                                         "Filter: OFF HSC Fc 10000 Hz Gain -2 dB Q 0.71\n"
                                         "Filter 4: ON XX Fc 1 Hz\n"
                                         "Channel: ALL\n"
                                         "Filter 5: ON HP Fc 20 Hz\n");
    ASSERT_EQ(bands.size(), 4u);
    EXPECT_EQ(bands[0], (EqBand{EqKind::LowShelf, EqChannels::All, 12, 105.0, 6.0, 0.70, true}));
    EXPECT_EQ(bands[1], (EqBand{EqKind::Peaking, EqChannels::All, 12, 2650.0, -3.4, 1.41, true}));
    EXPECT_EQ(bands[2], (EqBand{EqKind::HighShelf, EqChannels::Right, 12, 10000.0, -2.0, 0.71, false}));
    EXPECT_EQ(bands[3].kind, EqKind::HighPass);
    EXPECT_EQ(bands[3].channels, EqChannels::All);
    EXPECT_TRUE(parseEqualizerApo("nothing to see\n").empty());
}

// A value written with a plus sign, as many presets write a boost, is read as the number it is, not passed over.
TEST(EqText, AValueWithAPlusSignIsRead) {
    const auto bands = parseEqualizerApo("Preamp: +1.5 dB\n"
                                         "Filter 1: ON PK Fc +1000 Hz Gain +3.0 dB Q +1.41\n");
    ASSERT_EQ(bands.size(), 1u);
    EXPECT_EQ(bands[0], (EqBand{EqKind::Peaking, EqChannels::All, 12, 1000.0, 3.0, 1.41, true}));
}

// What a file brings is held to the ranges the settings keep, so a preset sounds the same after a restart, and what
// is not a finite number never reaches the Engine.
TEST(EqText, AnImportIsHeldToTheSettingsRanges) {
    EqImportNotes notes;
    const auto bands = parseEqualizerApo("Filter 1: ON PK Fc 1000 Hz Gain nan dB Q 1\n"
                                         "Filter 2: ON PK Fc inf Hz Gain 3 dB Q 1\n"
                                         "Filter 3: ON PK Fc 1000 Hz Gain 120 dB Q 0.001\n"
                                         "Filter 4: ON PK Fc 2000000 Hz Gain -80 dB Q 500\n"
                                         "Filter 5: ON PK Fc 500 Hz Gain 2 dB Q 1\n"
                                         "Filter 6: ON PK Fc 0.5 Hz Gain 2 dB Q 1\n",
                                         &notes);
    ASSERT_EQ(bands.size(), 4u);
    EXPECT_EQ(bands[0], (EqBand{EqKind::Peaking, EqChannels::All, 12, 1000.0, 60.0, 0.01, true}));
    EXPECT_EQ(bands[1], (EqBand{EqKind::Peaking, EqChannels::All, 12, 1e6, -60.0, 100.0, true}));
    EXPECT_EQ(bands[2], (EqBand{EqKind::Peaking, EqChannels::All, 12, 500.0, 2.0, 1.0, true}));
    EXPECT_EQ(bands[3], (EqBand{EqKind::Peaking, EqChannels::All, 12, 1.0, 2.0, 1.0, true}));
    EXPECT_EQ(notes.held, (std::vector<int>{3, 4, 6}));
    EXPECT_EQ(notes.dropped, (std::vector<int>{1, 2}));
    Settings settings;
    settings.eq.bands = bands;
    EXPECT_EQ(fromJson(toJson(settings)).eq.bands, bands) << "saved and read back as imported";
}

TEST(EqText, WritesWhatItReads) {
    const std::vector<EqBand> bands{{EqKind::Peaking, EqChannels::Left, 12, 1000.0, -4.5, 2.0, true},
                                    {EqKind::Notch, EqChannels::Right, 12, 60.0, 0.0, 8.0, false},
                                    {EqKind::LowPass, EqChannels::All, 12, 18000.0, 0.0, 0.71, true}};
    const auto text = formatEqualizerApo(bands, -3.25);
    EXPECT_TRUE(text.starts_with("Preamp: -3.3 dB")) << text;
    EXPECT_EQ(parseEqualizerApo(text), bands);
}

// Equalizer APO has no pass filter steeper than 12 dB/oct: a steeper Butterworth one is written as its second-order
// sections, which play its curve there and come back as those sections. An odd order loses its first-order section.
TEST(EqText, ASteepPassFilterIsWrittenAsItsButterworthSections) {
    const std::vector<EqBand> bands{{EqKind::LowPass, EqChannels::All, 48, 18000.0, 0.0, 0.71, true},
                                    {EqKind::HighPass, EqChannels::Left, 24, 20.0, 0.0, 0.71, false},
                                    {EqKind::LowPass, EqChannels::Right, 18, 9000.0, 0.0, 0.71, true}};
    const auto back = parseEqualizerApo(formatEqualizerApo(bands, 0.0));
    const size_t source[] = {0, 0, 0, 0, 1, 1, 2};
    const double qs[] = {0.51, 0.60, 0.90, 2.56, 0.54, 1.31, 1.00};
    ASSERT_EQ(back.size(), std::size(qs));
    for (size_t i = 0; i < back.size(); ++i) {
        const auto& band = bands[source[i]];
        EXPECT_EQ(back[i], (EqBand{band.kind, band.channels, 12, band.frequencyHz, 0.0, qs[i], band.enabled})) << i;
    }
}

TEST(SettingsBoundary, ClosingTheWindowMinimizesToTheTrayUntilSetToExit) {
    EXPECT_EQ(Settings{}.closeAction, CloseAction::Tray);
    EXPECT_FALSE(Settings{}.trayNoticeShown);
    Settings settings;
    settings.closeAction = CloseAction::Exit;
    settings.trayNoticeShown = true;
    const auto back = fromJson(toJson(settings));
    EXPECT_EQ(back.closeAction, CloseAction::Exit);
    EXPECT_TRUE(back.trayNoticeShown);
    const auto invalid = fromJson(R"({"closeAction":"hide","trayNoticeShown":"yes"})");
    EXPECT_EQ(invalid.closeAction, CloseAction::Tray);
    EXPECT_FALSE(invalid.trayNoticeShown);
}

TEST(SettingsBoundary, TheThemeFollowsWindowsUntilSetAndResetsWithTheInterface) {
    EXPECT_EQ(Settings{}.theme, Theme::System);
    Settings settings;
    for (const auto theme : {Theme::Light, Theme::Dark, Theme::System}) {
        settings.theme = theme;
        EXPECT_EQ(fromJson(toJson(settings)).theme, theme);
    }
    EXPECT_EQ(fromJson(R"({"theme":"sepia"})").theme, Theme::System);
    EXPECT_EQ(fromJson(R"({"theme":1})").theme, Theme::System);
    settings.theme = Theme::Dark;
    EXPECT_EQ(resetPlayback(settings).theme, Theme::Dark);
    EXPECT_EQ(resetInterface(settings).theme, Theme::System);
}

TEST(SettingsBoundary, TheBlackThemeIsSavedAsBlack) {
    Settings settings;
    settings.theme = Theme::Black;
    EXPECT_EQ(nlohmann::json::parse(toJson(settings))["theme"], "black");
    EXPECT_EQ(fromJson(R"({"theme":"black"})").theme, Theme::Black);
    EXPECT_EQ(fromJson(R"({"theme":"dark"})").theme, Theme::Dark);
}

TEST(SettingsBoundary, AllFieldsAndModesSurvivePersistence) {
    const auto file = caseFile(".json");
    for (auto mode : {KsMode::Auto, KsMode::WaveRtEvent, KsMode::WaveRtPoll, KsMode::Standard}) {
        Settings settings;
        settings.backend = Backend::Asio;
        settings.decoderByFormat[AudioFormat::Flac] = DecoderKind::Sndfile;
        settings.language = "zh-TW";
        settings.lastFile = L"C:\\music\\album.flac";
        settings.wasapi = {"endpoint", true, ResampleQuality::Quick, false, WasapiPeriod::Custom, 12.5, SampleType::Int24In32};
        settings.asio = {"driver", 1024, 2, 3, DsdOutput::Dop};
        settings.ks = {"filter|1", mode, 30, 8, 15, SampleType::Int32, DsdOutput::Pcm};
        settings.wasapi.fixedRate = 96000;
        settings.wasapi.pollBufferMs = 50;
        settings.wasapi.mmcssTask = MmcssTask::Playback;
        settings.wasapi.mmcssPriority = MmcssPriority::Critical;
        settings.wasapi.timing = {20, 500, 0};
        settings.asio.fixedRate = 352800;
        settings.asio.timing = {1, 2000, 3600};
        settings.ks.mmcssTask = MmcssTask::Disabled;
        settings.ks.mmcssPriority = MmcssPriority::Normal;
        settings.ks.timing = {60, 0, 30};
        saveSettings(settings, file);
        EXPECT_EQ(toJson(loadSettings(file)), toJson(settings));
        settings.language = "en-US";
        saveSettings(settings, file);
        EXPECT_EQ(loadSettings(file).language, "en-US");
        EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(file).concat(L".tmp")));
    }
    std::filesystem::remove(file);
}

// A program that opens settings.json for a moment without letting it be deleted, as a virus scanner or the search
// indexer can, holds up the save rather than failing it.
#if defined(_WIN32)
TEST(SettingsBoundary, ASettingsFileHeldForAMomentIsStillReplaced) {
    const auto file = caseFile(".json");
    Settings settings;
    saveSettings(settings, file);
    HANDLE held =
        CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(held, INVALID_HANDLE_VALUE);
    std::thread release([held] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CloseHandle(held);
    });
    settings.language = "en-US";
    EXPECT_NO_THROW(saveSettings(settings, file));
    release.join();
    EXPECT_EQ(loadSettings(file).language, "en-US");
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(file).concat(L".tmp")));
    std::filesystem::remove(file);
}
#endif

TEST(SettingsBoundary, OutputParametersDefaultAndRejectInvalidValues) {
    const Settings defaults;
    for (const PlaybackTiming* t : {&defaults.wasapi.timing, &defaults.asio.timing, &defaults.ks.timing})
        EXPECT_EQ(*t, (PlaybackTiming{10, 0, 1}));
    EXPECT_EQ(defaults.wasapi.fixedRate, 0u);
    EXPECT_EQ(defaults.wasapi.pollBufferMs, 200.0);
    EXPECT_EQ(defaults.wasapi.mmcssTask, MmcssTask::ProAudio);
    EXPECT_EQ(defaults.wasapi.mmcssPriority, MmcssPriority::High);
    EXPECT_EQ(defaults.ks.mmcssPriority, MmcssPriority::High);
    const auto parsed = fromJson(R"({"backend":"ks",
        "wasapi":{"fixedRate":12345,"pollBufferMs":5,"mmcssTask":"games","mmcssPriority":"low",
                  "predecodeSeconds":0,"formatChangeSilenceMs":2001,"releaseAfterPauseSeconds":-1},
        "asio":{"fixedRate":"48000","predecodeSeconds":2.5},
        "ks":{"fixedRate":768000,"mmcssTask":"playback","mmcssPriority":"critical","releaseAfterPauseSeconds":0}})");
    EXPECT_EQ(parsed.wasapi.fixedRate, 0u);
    EXPECT_EQ(parsed.wasapi.pollBufferMs, 200.0);
    EXPECT_EQ(parsed.wasapi.mmcssTask, MmcssTask::ProAudio);
    EXPECT_EQ(parsed.wasapi.mmcssPriority, MmcssPriority::High);
    EXPECT_EQ(parsed.wasapi.timing, (PlaybackTiming{10, 0, 1}));
    EXPECT_EQ(parsed.asio.fixedRate, 0u);
    EXPECT_EQ(parsed.asio.timing.predecodeSeconds, 10u);
    EXPECT_EQ(parsed.ks.fixedRate, 768000u);
    EXPECT_EQ(parsed.ks.mmcssTask, MmcssTask::Playback);
    EXPECT_EQ(parsed.ks.mmcssPriority, MmcssPriority::Critical);
    EXPECT_EQ(parsed.ks.timing.releaseAfterPauseSeconds, 0u);
    EXPECT_EQ(fixedRate(parsed), 768000u);
    EXPECT_EQ(&timing(parsed), &parsed.ks.timing);
}

TEST(SettingsBoundary, DsdOutputDefaultsToNativeOnAsioAndDopOnKs) {
    const Settings defaults;
    EXPECT_EQ(defaults.asio.dsdOutput, DsdOutput::Native);
    EXPECT_EQ(defaults.ks.dsdOutput, DsdOutput::Dop);
    EXPECT_EQ(defaults.wasapi.dsdOutput, DsdOutput::Dop);
    EXPECT_FALSE(defaults.convertDsdWhenUnsupported);
    for (const uint32_t rate : {defaults.wasapi.dsdPcmRate, defaults.asio.dsdPcmRate, defaults.ks.dsdPcmRate})
        EXPECT_EQ(rate, 176400u);
    const auto parsed = fromJson(R"({"convertDsdWhenUnsupported":true,
        "asio":{"dsdOutput":"dop","dsdPcmRate":88200},"ks":{"dsdOutput":"native","dsdPcmRate":352800},
        "wasapi":{"dsdOutput":"pcm"}})");
    EXPECT_TRUE(parsed.convertDsdWhenUnsupported);
    EXPECT_EQ(parsed.asio.dsdOutput, DsdOutput::Dop);
    EXPECT_EQ(parsed.asio.dsdPcmRate, 88200u);
    EXPECT_EQ(parsed.ks.dsdOutput, DsdOutput::Dop); // KS has no native DSD
    EXPECT_EQ(parsed.ks.dsdPcmRate, 352800u);
    EXPECT_EQ(parsed.wasapi.dsdOutput, DsdOutput::Pcm);
    EXPECT_EQ(fromJson(toJson(parsed)).asio, parsed.asio);
    const auto unknown = fromJson(R"({"convertDsdWhenUnsupported":"yes","asio":{"dsdOutput":"both","dsdPcmRate":96000},
        "ks":{"dsdOutput":7},"wasapi":{"dsdOutput":"native"}})");
    EXPECT_FALSE(unknown.convertDsdWhenUnsupported);
    EXPECT_EQ(unknown.asio.dsdOutput, DsdOutput::Native);
    EXPECT_EQ(unknown.asio.dsdPcmRate, 176400u);
    EXPECT_EQ(unknown.ks.dsdOutput, DsdOutput::Dop);
    EXPECT_EQ(unknown.wasapi.dsdOutput, DsdOutput::Dop); // WASAPI has no native DSD
}

// CoreAudio keeps WASAPI's settings that the Mac uses, under the same names, and is the Mac's new default.
TEST(SettingsBoundary, CoreAudioSettingsSurvivePersistenceAndDefaultAsWasapis) {
    Backend backend{};
    ASSERT_TRUE(backendFromId("coreaudio", backend));
    EXPECT_EQ(backend, Backend::CoreAudio);
    EXPECT_STREQ(backendName(Backend::CoreAudio), "CoreAudio");
    EXPECT_TRUE(isLocalOutput(Backend::CoreAudio));
#if defined(__APPLE__)
    EXPECT_EQ(newSettings().backend, Backend::CoreAudio);
#else
    EXPECT_EQ(newSettings().backend, Backend::Wasapi);
#endif
    EXPECT_TRUE(newSettings().coreaudio.deviceId.empty());

    const CoreAudioSettings defaults;
    const WasapiSettings wasapi;
    EXPECT_EQ(defaults.shared, wasapi.shared);
    EXPECT_EQ(defaults.sharedResampleQuality, wasapi.sharedResampleQuality);
    EXPECT_EQ(defaults.dsdOutput, DsdOutput::Dop);
    EXPECT_EQ(defaults.dsdPcmRate, wasapi.dsdPcmRate);
    EXPECT_EQ(defaults.filter, wasapi.filter);
    EXPECT_EQ(defaults.timing, wasapi.timing);
    EXPECT_EQ(fromJson("{}").coreaudio, defaults);

    Settings settings;
    settings.backend = Backend::CoreAudio;
    settings.coreaudio = {.deviceId = "AppleUSBAudioEngine:Chord:DAVE",
                          .shared = true,
                          .sharedResampleQuality = ResampleQuality::VeryHigh,
                          .dsdOutput = DsdOutput::Pcm,
                          .dsdPcmRate = 352800,
                          .fixedRate = 96000,
                          .upsampling = Upsampling::IntegerMultiple,
                          .upsamplingMultiple = 4,
                          .filter = {ResampleQuality::Quick, FilterPhase::Minimum, FilterPassband::Steep, 5},
                          .dsdUpsampling = {DsdUpsampling::Set, 4, 256, true},
                          .dspOnDsd = true,
                          .maxSampleRate = 384000,
                          .maxDsdRate = 128,
                          .timing = {20, 500, 0}};
    const auto json = nlohmann::json::parse(toJson(settings));
    EXPECT_EQ(json["backend"], "coreaudio");
    EXPECT_EQ(json["coreaudio"]["device"], "AppleUSBAudioEngine:Chord:DAVE");
    EXPECT_EQ(json["coreaudio"]["shareMode"], "shared");
    EXPECT_FALSE(json["coreaudio"].contains("eventDriven") || json["coreaudio"].contains("mmcssTask"));
    const auto read = fromJson(toJson(settings));
    EXPECT_EQ(read.backend, Backend::CoreAudio);
    EXPECT_EQ(read.coreaudio, settings.coreaudio);
    EXPECT_EQ(fromJson(R"({"coreaudio":{"dsdOutput":"native"}})").coreaudio.dsdOutput, DsdOutput::Dop);

    EXPECT_TRUE(sharedMode(settings));
    EXPECT_EQ(resampleFilter(settings).quality, ResampleQuality::VeryHigh);
    EXPECT_EQ(fixedRate(settings), 0u); // shared mode plays at the device's rate
    settings.coreaudio.shared = false;
    EXPECT_FALSE(sharedMode(settings));
    EXPECT_EQ(fixedRate(settings), 96000u);
    EXPECT_EQ(maxSampleRate(settings), 384000u);
    EXPECT_EQ(&timing(settings), &settings.coreaudio.timing);
}

TEST(SettingsBoundary, InvalidRootIsRejected) {
    for (const char* value : {"null", "[]", "123", "true", "\"text\""}) EXPECT_THROW(fromJson(value), std::exception);
}

TEST(SettingsBoundary, OutOfRangeNumericValuesUseDefaults) {
    const auto settings = fromJson(R"({"asio":{"bufferSize":1e100,"outLeft":-1,"outRight":1e100},
        "wasapi":{"customPeriodMs":-1},"ks":{"bufferMs":1e100,"packetCount":1e100,"packetMs":-1}})");
    EXPECT_EQ(settings.asio, Settings{}.asio);
    EXPECT_EQ(settings.wasapi, Settings{}.wasapi);
    EXPECT_EQ(settings.ks, Settings{}.ks);
    EXPECT_EQ(fromJson(R"({"asio":{"outLeft":1.5},"ks":{"packetCount":3.7}})").asio.outLeft, 0);
    EXPECT_EQ(fromJson(R"({"ks":{"packetCount":3.7}})").ks.packetCount, 4);
}

TEST(SettingsBoundary, MissingFileUsesDefaultsAndWriteFailureIsReported) {
    const auto missing = caseFile("-missing") / "settings.json";
    EXPECT_EQ(toJson(loadSettings(missing)), toJson(newSettings()));
    EXPECT_THROW(saveSettings({}, missing), std::runtime_error);
}

TEST(SettingsBoundary, FailedReplacementPreservesDestination) {
    const auto directory = caseFile("-destination");
    std::filesystem::create_directories(directory);
    EXPECT_THROW(saveSettings({}, directory), std::runtime_error);
    EXPECT_TRUE(std::filesystem::is_directory(directory));
    std::filesystem::remove(directory);
    std::filesystem::remove(std::filesystem::path(directory).concat(L".tmp"));
}

TEST(FlacStreamInfoBoundary, MissingAndTruncatedFilesAreRejectedWithoutMutatingOutput) {
    SourceInfo result{123, 1, 8, 42};
    EXPECT_FALSE(readFlacStreamInfo(caseFile("-missing"), result));
    const auto file = caseFile(".flac");
    const auto valid = streamInfo();
    for (size_t size : {0u, 3u, 9u, 10u, 41u}) {
        writeBytes(file, {valid.begin(), valid.begin() + ptrdiff_t(size)});
        EXPECT_FALSE(readFlacStreamInfo(file, result));
        EXPECT_EQ(result.sampleRate, 123u);
        EXPECT_EQ(result.totalFrames, 42u);
    }
    std::filesystem::remove(file);
}

TEST(FlacStreamInfoBoundary, RejectsInvalidMetadataLengthAndParameters) {
    const auto file = caseFile(".flac");
    const auto valid = streamInfo();
    for (uint8_t length : {uint8_t(0), uint8_t(33), uint8_t(35)}) {
        auto bytes = valid;
        bytes[7] = length;
        writeBytes(file, bytes);
        SourceInfo result;
        EXPECT_FALSE(readFlacStreamInfo(file, result)) << int(length);
    }
    auto bytes = valid;
    bytes[18] = bytes[19] = 0;
    bytes[20] &= 0x0F;
    writeBytes(file, bytes);
    SourceInfo result;
    EXPECT_FALSE(readFlacStreamInfo(file, result));
    bytes = valid;
    bytes[4] = 1;
    writeBytes(file, bytes);
    EXPECT_FALSE(readFlacStreamInfo(file, result));
    std::filesystem::remove(file);
}

TEST(FlacStreamInfoBoundary, ReadsId3PrefixAndClearsAbsentMd5) {
    auto bytes = streamInfo();
    std::vector<uint8_t> prefixed{'I', 'D', '3', 4, 0, 0, 0, 0, 0, 3, 1, 2, 3};
    prefixed.insert(prefixed.end(), bytes.begin(), bytes.end());
    const auto file = caseFile(".flac");
    writeBytes(file, prefixed);
    SourceInfo result;
    ASSERT_TRUE(readFlacStreamInfo(file, result));
    EXPECT_EQ(result.sampleRate, 96000u);
    EXPECT_EQ(result.totalFrames, 192000u);
    EXPECT_TRUE(result.md5);
    std::fill(bytes.begin() + 26, bytes.end(), 0);
    writeBytes(file, bytes);
    ASSERT_TRUE(readFlacStreamInfo(file, result));
    EXPECT_FALSE(result.md5);
    std::filesystem::remove(file);
}

TEST(Md5, KnownVectorsAndIncrementalUpdates) {
    struct Vector {
        const char* input;
        const char* expected;
    };
    for (const auto& vector : {Vector{"", "d41d8cd98f00b204e9800998ecf8427e"}, Vector{"abc", "900150983cd24fb0d6963f7d28e17f72"},
                               Vector{"message digest", "f96b697d7cb7938d525a2f31aaf161d0"}}) {
        Md5 md5;
        md5.update(nullptr, 0);
        for (const char* p = vector.input; *p; ++p) md5.update(p, 1);
        EXPECT_EQ(toHex(md5.finish()), vector.expected);
    }
}

TEST(Md5, FinishedHashRejectsFurtherUpdatesAndFinalization) {
    Md5 hash;
    hash.finish();
    EXPECT_THROW(hash.update("a", 1), std::runtime_error);
    EXPECT_THROW(hash.finish(), std::runtime_error);
}

TEST(FlacMd5, InvalidDepthIsRejected) {
    for (auto bits : {0u, 8u, 20u, 32u, 33u, std::numeric_limits<uint32_t>::max()})
        EXPECT_THROW({ FlacMd5 invalid(bits); }, std::invalid_argument);
}

TEST(FlacMd5, SignedPcmMatchesIndependentLittleEndianBytes) {
    const std::array<int32_t, 5> pcm{0, 1, -1, -32768, 32767};
    const std::vector<uint8_t> pcm16{0, 0, 1, 0, 255, 255, 0, 128, 255, 127};
    const std::vector<uint8_t> pcm24{0, 0, 0, 1, 0, 0, 255, 255, 255, 0, 128, 255, 255, 127, 0};
    for (auto bits : {16u, 24u}) {
        const auto& bytes = bits == 16 ? pcm16 : pcm24;
        Md5 expected;
        expected.update(bytes.data(), bytes.size());
        FlacMd5 actual(bits);
        actual.update(pcm.data(), 2);
        actual.update(pcm.data() + 2, 3);
        EXPECT_EQ(actual.finish(), expected.finish());
    }
}

#if defined(_WIN32)
TEST(Text, UnicodeAndEmbeddedNullRoundTrip) {
    const std::wstring wide = L"Camel \u97F3\u6A02 \U0001F42A";
    EXPECT_EQ(toWide(toUtf8(wide)), wide);
    const std::string embedded("a\0b", 3);
    EXPECT_EQ(toUtf8(toWide(embedded)), embedded);
    EXPECT_TRUE(toWide("").empty());
    EXPECT_TRUE(toUtf8(L"").empty());
}

TEST(Text, LongPathsNormalizeRelativeDriveAndUncPaths) {
    EXPECT_EQ(longPath(L"C:\\music\\..\\album.flac"), L"\\\\?\\C:\\album.flac");
    EXPECT_EQ(longPath(L"\\\\server\\share\\album.flac"), L"\\\\?\\UNC\\server\\share\\album.flac");
    EXPECT_EQ(longPath(L"\\\\?\\C:\\album.flac"), L"\\\\?\\C:\\album.flac");
    EXPECT_EQ(longPath(L"album.flac"), L"\\\\?\\" + (std::filesystem::current_path() / L"album.flac").wstring());
}
#endif

} // namespace
