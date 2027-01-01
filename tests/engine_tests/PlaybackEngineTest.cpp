// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <fstream>
#include <optional>
#include <thread>
#include <mutex>
#include <vector>

#include "Engine/PlaybackEngine.h"
#include "Engine/decode/IDecoder.h"
#include "Common/util/Log.h"
#include "Common/util/ScopeExit.h"
#include "TestUtil.h"

using namespace camel;
using namespace camel::audio;
using namespace std::chrono_literals;

namespace {

struct OutputProbe {
    std::mutex renderMutex;
    IRenderSource* source = nullptr;
    DeviceFormat format;
    std::atomic<int> creations = 0, opens = 0, starts = 0, pauses = 0, closes = 0; // read while the Engine runs
    bool accepts = true;
    std::optional<ErrorCode> openError, startError, pauseError;
    bool unexpectedStartError = false;
    std::atomic<bool> statusFails = false;
    std::optional<uint32_t> onlyRate;
    std::atomic<uint32_t> bufferFrames{256};
    std::atomic<uint64_t> heldFrames{0}; // rendered frames not played yet, as a network player holds them
    std::atomic<uint64_t> renderedFrames{0};
    std::atomic<int64_t> playsByTheClockSince{0};
};

class ManualOutput final : public IOutput {
public:
    explicit ManualOutput(OutputProbe& probe) : probe_(probe) { ++probe_.creations; }
    bool supports(const DeviceFormat& f) override {
        return probe_.accepts && (!probe_.onlyRate || f.sampleRate == *probe_.onlyRate);
    }
    void open(const DeviceFormat& format, IRenderSource* source) override {
        ++probe_.opens;
        if (probe_.openError) throw Error(*probe_.openError, "injected open failure");
        probe_.format = format;
        probe_.source = source;
    }
    void start() override {
        ++probe_.starts;
        if (probe_.startError) throw Error(*probe_.startError, "injected start failure");
        if (probe_.unexpectedStartError) throw std::runtime_error("unexpected start failure");
    }
    void pause() override {
        ++probe_.pauses;
        if (probe_.pauseError) throw Error(*probe_.pauseError, "injected pause failure");
    }
    void close() override {
        std::lock_guard lock(probe_.renderMutex);
        ++probe_.closes;
        probe_.source = nullptr;
    }
    OutputStatus status() const override {
        if (probe_.statusFails) throw std::runtime_error("injected status failure");
        OutputStatus status{"Manual test output", probe_.bufferFrames, "No hardware"};
        status.heldFrames = probe_.heldFrames;
        status.renderedFrames = probe_.renderedFrames;
        if (const int64_t since = probe_.playsByTheClockSince) {
            std::this_thread::sleep_for(30ms);
            status.renderedFrames = uint64_t(std::chrono::steady_clock::now().time_since_epoch().count() - since) / 100'000;
        }
        return status;
    }
    void fail(ErrorCode code) { raiseError(Error(code, "injected asynchronous failure")); }
    void restart() { raiseRestart(); }

private:
    OutputProbe& probe_;
};

class EngineStateTest : public ::testing::Test {
protected:
    OutputProbe probe;
    ManualOutput* output = nullptr;
    Settings settings;
    std::unique_ptr<PlaybackEngine> engine;

    void SetUp() override {
        engine = std::make_unique<PlaybackEngine>(settings, [&](const Settings&) {
            auto result = std::make_unique<ManualOutput>(probe);
            output = result.get();
            return result;
        });
    }
    void open() {
        engine->openAndPlay(testutil::testFile("24-96k"));
        engine->waitIdle();
    }
    // A pause then keeps the device open however long it lasts, rather than closing it after a second.
    void keepDeviceWhenPaused() {
        settings.wasapi.timing.releaseAfterPauseSeconds = 0;
        engine.reset();
        SetUp();
    }
    // Pulls like a device that waits for the Engine: the device ring holds only a short lead, so a long pull takes
    // several renders. Stops when the stream ends or nothing arrives for a second.
    size_t pull(size_t frames) {
        std::lock_guard lock(probe.renderMutex);
        if (!probe.source) return 0;
        std::vector<uint8_t> buffer(frames * probe.format.bytesPerFrame());
        size_t done = 0;
        auto idleSince = std::chrono::steady_clock::now();
        while (done < frames && std::chrono::steady_clock::now() - idleSince < 1s) {
            const auto got = probe.source->render(buffer.data() + done * probe.format.bytesPerFrame(), frames - done);
            if (got) {
                done += got;
                idleSince = std::chrono::steady_clock::now();
            } else {
                std::this_thread::sleep_for(1ms);
            }
        }
        return done;
    }
};

TEST_F(EngineStateTest, IdleCommandsDoNotCreateOutput) {
    engine->play();
    engine->pause();
    engine->togglePause();
    engine->stop();
    engine->waitIdle();
    EXPECT_EQ(probe.creations, 0);
    EXPECT_EQ(engine->snapshot().state, PlayState::Stopped);
    EXPECT_FALSE(engine->showControlPanel());
    EXPECT_FALSE(engine->waitForState(PlayState::Playing, 1ms));
}

TEST_F(EngineStateTest, LoadPublishesMetadataWithoutPlaying) {
    const auto file = testutil::testFile("24-96k");
    engine->load(file);
    engine->waitIdle();
    const auto snapshot = engine->snapshot();
    EXPECT_EQ(snapshot.state, PlayState::Stopped);
    EXPECT_EQ(snapshot.file, file);
    ASSERT_TRUE(snapshot.source);
    EXPECT_EQ(snapshot.total, 192000u);
    EXPECT_EQ(snapshot.source->bitsPerSample, 24u);
    EXPECT_FALSE(snapshot.output);
    EXPECT_FALSE(snapshot.error);
    EXPECT_EQ(probe.creations, 0);
    engine->play();
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
}

TEST_F(EngineStateTest, ThePositionNamesTheMomentItsFramesWereHandedOver) {
    open();
    const auto opened = engine->snapshot();
    EXPECT_EQ(opened.position, 0u);
    const auto before = std::chrono::steady_clock::now();
    EXPECT_LE(opened.positionAt, before);
    ASSERT_EQ(pull(123), 123u);
    const auto after = std::chrono::steady_clock::now();
    const auto snap = engine->snapshot();
    EXPECT_EQ(snap.position, 123u);
    EXPECT_GE(snap.positionAt, before);
    EXPECT_LE(snap.positionAt, after);
}

TEST_F(EngineStateTest, PauseResumeAndTogglePreservePosition) {
    open();
    ASSERT_EQ(engine->snapshot().state, PlayState::Playing);
    ASSERT_EQ(pull(123), 123u);
    engine->pause();
    engine->pause();
    engine->waitIdle();
    EXPECT_EQ(probe.pauses, 0); // the device plays silence a while before it stops
    EXPECT_EQ(engine->snapshot().position, 123u);
    EXPECT_EQ(engine->snapshot().state, PlayState::Paused);
    engine->play();
    engine->play();
    engine->waitIdle();
    EXPECT_EQ(probe.starts, 1); // still running
    engine->togglePause();
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().state, PlayState::Paused);
    engine->togglePause();
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
    EXPECT_EQ(engine->snapshot().position, 123u);
}

TEST_F(EngineStateTest, RendersNothingWhilePaused) {
    open();
    ASSERT_EQ(pull(10), 10u);
    engine->pause();
    engine->waitIdle();
    EXPECT_EQ(pull(100), 0u);
    EXPECT_EQ(engine->snapshot().position, 10u);
    engine->play();
    engine->waitIdle();
    EXPECT_EQ(pull(5), 5u);
    EXPECT_EQ(engine->snapshot().position, 15u);
}

TEST_F(EngineStateTest, QueuedFileFollowsWithoutReopeningTheDevice) {
    const auto next = testutil::generatedFile({"gapless-next-24-96k", 96000, 24, 2, 0.5});
    open();
    ASSERT_TRUE(engine->queueNext(next));
    EXPECT_EQ(engine->snapshot().queuedFiles, 1u);
    // A device takes seconds to play the current file; this test pulls it at once, so first let the decoder reach
    // the queued file.
    for (int i = 0; i < 200 && !engine->snapshot().nextSlotFree; ++i) std::this_thread::sleep_for(5ms);
    ASSERT_TRUE(engine->snapshot().nextSlotFree);
    size_t frames = 0;
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (engine->snapshot().state != PlayState::Stopped && std::chrono::steady_clock::now() < deadline) {
        frames += pull(4096);
        engine->waitIdle();
        const auto s = engine->snapshot();
        if (s.transitions == 1 && s.file == next) {
            EXPECT_EQ(s.queuedFiles, 0u);
            EXPECT_EQ(s.total, 48000u);
            EXPECT_LE(s.position, 48000u);
        }
    }
    const auto s = engine->snapshot();
    EXPECT_EQ(s.state, PlayState::Stopped);
    EXPECT_EQ(s.transitions, 1u);
    EXPECT_FALSE(s.error) << s.errorDetail;
    EXPECT_EQ(frames, 192000u + 48000u);
    EXPECT_EQ(probe.opens, 1);
}

// A network player still plays the track being left after the next one has been sent to it: that track shows where it
// is heard, counted in its own frames on a stream resampled from 96 to 48 kHz.
TEST(EngineNetworkPlayer, ThePositionCountsFromWhatTheOutputHadTakenWhenItSaidWhatItHolds) {
    OutputProbe probe;
    Settings settings;
    settings.backend = Backend::Network;
    PlaybackEngine engine(settings, [&](const Settings&) { return std::make_unique<ManualOutput>(probe); });
    engine.openAndPlay(testutil::testFile("24-96k"));
    engine.waitIdle();
    size_t pulled = 0;
    {
        std::lock_guard lock(probe.renderMutex);
        std::vector<uint8_t> buffer(size_t(4096) * probe.format.bytesPerFrame());
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (pulled < 50000 && std::chrono::steady_clock::now() < deadline) {
            const size_t got = probe.source->render(buffer.data(), std::min<size_t>(4096, 50000 - pulled));
            if (!got) std::this_thread::sleep_for(1ms);
            pulled += got;
        }
    }
    ASSERT_EQ(pulled, 50000u);
    probe.heldFrames = 10000;
    probe.renderedFrames = 40000;
    uint64_t position = 0;
    for (int i = 0; i < 100 && position == 0; ++i) {
        engine.waitIdle();
        position = engine.snapshot().position;
        std::this_thread::sleep_for(10ms);
    }
    EXPECT_EQ(position, 30000u);
}

TEST(EngineNetworkPlayer, ThePositionsMomentIsWhenTheOutputAnswered) {
    OutputProbe probe;
    Settings settings;
    settings.backend = Backend::Network;
    PlaybackEngine engine(settings, [&](const Settings&) { return std::make_unique<ManualOutput>(probe); });
    engine.openAndPlay(testutil::testFile("24-96k"));
    engine.waitIdle();
    const int64_t since = std::chrono::steady_clock::now().time_since_epoch().count();
    probe.playsByTheClockSince = since;
    double worst = 0;
    size_t checked = 0;
    for (int i = 0; i < 40; ++i) {
        std::this_thread::sleep_for(25ms);
        const auto snap = engine.snapshot();
        const int64_t at = snap.positionAt.time_since_epoch().count();
        if (snap.position == 0 || at <= since) continue;
        worst = std::max(worst, std::abs(double(snap.position) - double(at - since) / 100'000));
        ++checked;
    }
    EXPECT_GT(checked, 10U);
    EXPECT_LE(worst, 10.0) << "frames, at ten a millisecond";
}

TEST(EngineNetworkPlayer, TheTrackBeingLeftShowsItsOwnPositionOnAResampledStream) {
    OutputProbe probe;
    probe.onlyRate = 48000;
    Settings settings;
    settings.backend = Backend::Network;
    PlaybackEngine engine(settings, [&](const Settings&) { return std::make_unique<ManualOutput>(probe); });
    const auto next = testutil::generatedFile({"leaving-next-24-96k", 96000, 24, 2, 0.5});
    engine.openAndPlay(testutil::testFile("24-96k")); // 192000 frames: 96000 at 48 kHz
    engine.waitIdle();
    ASSERT_EQ(probe.format.sampleRate, 48000u);
    ASSERT_TRUE(engine.queueNext(next));
    for (int i = 0; i < 200 && !engine.snapshot().nextSlotFree; ++i) std::this_thread::sleep_for(5ms);
    // The whole first track and 1000 frames of the next go to the player, which has played all but the last 24000 of
    // the first: half a second of it, 48000 of its own frames, is still to be heard.
    probe.heldFrames = 1'000'000'000; // the player holds everything until it is told what it has played
    size_t pulled = 0;
    {
        std::lock_guard lock(probe.renderMutex);
        std::vector<uint8_t> buffer(size_t(4096) * probe.format.bytesPerFrame());
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (pulled < 97000 && std::chrono::steady_clock::now() < deadline) {
            const size_t got = probe.source->render(buffer.data(), std::min<size_t>(4096, 97000 - pulled));
            if (!got) std::this_thread::sleep_for(1ms);
            pulled += got;
        }
    }
    ASSERT_EQ(pulled, 97000u);
    probe.renderedFrames = 97000;
    probe.heldFrames = 97000 - 72000;
    uint64_t position = 0;
    for (int i = 0; i < 100; ++i) {
        engine.waitIdle();
        position = engine.snapshot().position;
        if (position > 0 && position < 192000) break;
        std::this_thread::sleep_for(10ms);
    }
    EXPECT_NEAR(double(position), 144000.0, 4.0);
    EXPECT_EQ(engine.snapshot().file, testutil::testFile("24-96k")) << "the track being left is still shown";
    engine.stop();
    engine.waitIdle();
}

// The ASIO panel of a driver that cannot load says why, and is not a playback failure: the play state, the count of
// track ends and the playback error stay as they were.
TEST(EngineAsioPanel, APanelThatCannotOpenLeavesPlaybackAsItWas) {
    Settings settings;
    settings.backend = Backend::Asio;
    PlaybackEngine engine(settings, [](const Settings&) -> std::unique_ptr<IOutput> {
        throw Error(ErrorCode::DeviceNotFound, "the ASIO driver cannot be loaded");
    });
    const auto before = engine.snapshot();
    EXPECT_THROW(engine.showControlPanel(), Error);
    engine.waitIdle();
    const auto after = engine.snapshot();
    EXPECT_EQ(after.state, before.state);
    EXPECT_EQ(after.trackEnds, before.trackEnds);
    EXPECT_FALSE(after.error);
}

std::optional<Md5State> awaitMd5(PlaybackEngine& engine, Md5State expected) {
    for (int i = 0; i < 200 && engine.snapshot().md5 != expected; ++i) std::this_thread::sleep_for(5ms);
    return engine.snapshot().md5;
}

TEST_F(EngineStateTest, Md5IsVerifiedOnlyForAWholeDecodeAndUnavailableWithoutAReference) {
    open();
    EXPECT_EQ(awaitMd5(*engine, Md5State::Verified), Md5State::Verified);
    engine->seek(96000);
    engine->waitIdle();
    EXPECT_EQ(awaitMd5(*engine, Md5State::Incomplete), Md5State::Incomplete);
    engine->openAndPlay(testutil::generatedFile({"md5-missing-24-96k", 96000, 24, 2, 0.5, false}));
    engine->waitIdle();
    EXPECT_EQ(awaitMd5(*engine, Md5State::Unavailable), Md5State::Unavailable);
}

TEST_F(EngineStateTest, Md5StaysWithTheAudibleTrackWhileTheDecoderReadsTheQueuedOne) {
    const testaudio::GenSpec spec{"md5-next-24-96k-wav", 96000, 24, 2, 0.5};
    const auto next = testutil::tempDir() / "md5-next-24-96k.wav";
    testaudio::writeWav(next, testaudio::makeSignal(spec), spec.sampleRate, spec.bits, spec.channels);
    open();
    ASSERT_TRUE(engine->queueNext(next));
    for (int i = 0; i < 200 && !engine->snapshot().nextSlotFree; ++i) std::this_thread::sleep_for(5ms);
    ASSERT_TRUE(engine->snapshot().nextSlotFree);
    EXPECT_EQ(awaitMd5(*engine, Md5State::Verified), Md5State::Verified);
    EXPECT_EQ(engine->snapshot().transitions, 0u);

    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (engine->snapshot().transitions == 0 && std::chrono::steady_clock::now() < deadline) {
        pull(4096);
        engine->waitIdle();
    }
    ASSERT_EQ(engine->snapshot().transitions, 1u);
    EXPECT_FALSE(engine->snapshot().md5);
}

TEST_F(EngineStateTest, QueuedFileOfAnotherContainerFollowsWithoutReopeningTheDevice) {
    const testaudio::GenSpec spec{"gapless-next-24-96k-wav", 96000, 24, 2, 0.5};
    const auto next = testutil::tempDir() / "gapless-next-24-96k.wav";
    testaudio::writeWav(next, testaudio::makeSignal(spec), spec.sampleRate, spec.bits, spec.channels);
    open();
    ASSERT_TRUE(engine->queueNext(next));
    for (int i = 0; i < 200 && !engine->snapshot().nextSlotFree; ++i) std::this_thread::sleep_for(5ms);
    ASSERT_TRUE(engine->snapshot().nextSlotFree);
    size_t frames = 0;
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    bool sawWav = false;
    while (engine->snapshot().state != PlayState::Stopped && std::chrono::steady_clock::now() < deadline) {
        frames += pull(4096);
        engine->waitIdle();
        const auto s = engine->snapshot();
        if (s.transitions == 1 && s.file == next) {
            sawWav = true;
            EXPECT_EQ(s.format, AudioFormat::Wav);
            EXPECT_EQ(s.total, 48000u);
        }
    }
    const auto s = engine->snapshot();
    EXPECT_TRUE(sawWav);
    EXPECT_EQ(s.transitions, 1u);
    EXPECT_FALSE(s.error) << s.errorDetail;
    EXPECT_EQ(frames, 192000u + 48000u);
    EXPECT_EQ(probe.opens, 1);
}

TEST_F(EngineStateTest, QueuedFileWithAnotherOutputFormatIsRefused) {
    open();
    EXPECT_FALSE(engine->queueNext(testutil::testFile("16-44.1k")));
    EXPECT_EQ(engine->snapshot().queuedFiles, 0u);
}

TEST_F(EngineStateTest, WithCrossfadeAQueuedFileInAnotherFormatOverlapsAndIsConverted) {
    settings.crossfade = {true, 1.0};
    engine->applySettings(settings);
    const auto next = testutil::generatedFile({"crossfade-next-16-44.1k", 44100, 16, 2, 2.0});
    open();
    ASSERT_TRUE(engine->queueNext(next, 0.0, 1000));
    for (int i = 0; i < 200 && !engine->snapshot().nextSlotFree; ++i) std::this_thread::sleep_for(5ms);
    size_t frames = 0;
    std::optional<OutputPlan> converted;
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (engine->snapshot().state != PlayState::Stopped && std::chrono::steady_clock::now() < deadline) {
        frames += pull(4096);
        engine->waitIdle();
        const auto s = engine->snapshot();
        if (s.transitions == 1 && s.plan) converted = s.plan;
    }
    const auto s = engine->snapshot();
    EXPECT_FALSE(s.error) << s.errorDetail;
    EXPECT_EQ(s.transitions, 1u);
    ASSERT_TRUE(converted);
    EXPECT_TRUE(converted->resample);
    EXPECT_EQ(converted->crossfadeSeconds, 1.0);
    EXPECT_EQ(probe.opens, 1);
    // Two seconds at 96 kHz, then two at 44.1 kHz converted to 96 kHz, overlapping by one second.
    EXPECT_NEAR(double(frames), 192000.0 + 192000.0 - 96000.0, 200.0);
}

TEST_F(EngineStateTest, AManualCrossfadeMakesTheFileCurrentAtOnceAndCountsItFromItsFade) {
    settings.crossfade = {true, 1.0};
    engine->applySettings(settings);
    const auto next = testutil::generatedFile({"crossfade-manual-24-96k", 96000, 24, 2, 0.5});
    open();
    ASSERT_EQ(pull(9600), 9600u);
    engine->crossfadeTo(next);
    engine->waitIdle();
    auto s = engine->snapshot();
    EXPECT_EQ(s.file, next);
    EXPECT_EQ(s.position, 0u);
    EXPECT_EQ(s.total, 48000u);
    // The Server picked the file itself: no queued file became audible.
    EXPECT_EQ(s.transitions, 0u);
    size_t frames = 0;
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (engine->snapshot().state != PlayState::Stopped && std::chrono::steady_clock::now() < deadline) {
        frames += pull(4096);
        engine->waitIdle();
    }
    s = engine->snapshot();
    EXPECT_FALSE(s.error) << s.errorDetail;
    EXPECT_EQ(s.transitions, 0u);
    EXPECT_EQ(probe.opens, 1);
    // The new file whole, after what the first one still had to play: the device ring's lead and at most the second
    // it keeps while the new one starts decoding. The rest of its two seconds was dropped.
    EXPECT_GT(frames, 48000u);
    EXPECT_LT(frames, 48000u + 96000u + 96000u / 2);
}

// A queued track whose start is already on its way to the device is heard before a manual crossfade's file: the
// chosen file stays at its start until its own seam, not from the queued track's.
TEST_F(EngineStateTest, AManualCrossfadeAfterAQueuedTrackStartedWaitsForItsOwnSeam) {
    settings.crossfade = {true, 1.0};
    engine->applySettings(settings);
    const auto first = testutil::generatedFile({"crossfade-seam-first", 96000, 24, 2, 0.5});
    const auto queued = testutil::generatedFile({"crossfade-seam-queued", 96000, 24, 2, 2.0});
    const auto chosen = testutil::generatedFile({"crossfade-seam-chosen", 96000, 24, 2, 3.0});
    engine->openAndPlay(first);
    engine->waitIdle();
    ASSERT_TRUE(engine->queueNext(queued));
    engine->waitIdle();
    // To 50 ms before the first file's end; the Engine then fills its 250 ms device ring again, the first file's last frames
    // and the queued track's start behind them.
    ASSERT_EQ(pull(48000 - 4800), 48000u - 4800);
    std::this_thread::sleep_for(300ms);
    engine->crossfadeTo(chosen);
    engine->waitIdle();
    ASSERT_EQ(engine->snapshot().file, chosen);
    // 10 ms at a time until the chosen file's position moves.
    size_t pulled = 0;
    while (pulled < 96000 && engine->snapshot().position == 0) {
        pulled += pull(960);
        engine->waitIdle();
    }
    EXPECT_GT(pulled, 4800u + 9600u) << "the chosen file counted from the queued track's start";
}

// A change during a crossfade mixes what that fade would still play while the Engine's DSP stage waits. At 384 kHz, with
// a ten-second crossfade between tracks that are resampled, the change takes well under the 250 ms the device ring
// holds.
TEST_F(EngineStateTest, AChangeDuringALongCrossfadeKeepsTheDeviceFed) {
    settings.crossfade = {true, 10.0};
    settings.convertWhenUnsupported = true;
    engine->applySettings(settings);
    probe.onlyRate = 384000;
    const auto first = testutil::generatedFile({"long-fade-first", 44100, 16, 2, 25.0});
    const auto queued = testutil::generatedFile({"long-fade-queued", 44100, 16, 2, 30.0});
    const auto chosen = testutil::generatedFile({"long-fade-chosen", 44100, 16, 2, 30.0});
    engine->openAndPlay(first);
    engine->waitIdle();
    ASSERT_TRUE(engine->queueNext(queued, 0.0, 10000));
    engine->waitIdle();
    // A second into the fade, which starts ten seconds before the first file's end.
    ASSERT_EQ(pull(size_t{384000} * 16), size_t{384000} * 16);
    const auto started = std::chrono::steady_clock::now();
    engine->crossfadeTo(chosen);
    engine->waitIdle();
    const auto took = std::chrono::steady_clock::now() - started;
    EXPECT_EQ(engine->snapshot().file, chosen);
    EXPECT_LT(took, 200ms * testutil::kSlowdown) << std::chrono::duration<double, std::milli>(took).count() << " ms";
}

// A stream output, as AirPlay is, learns at each seam which track follows: after a manual crossfade, the one that
// plays, not the one queued before it, at that seam and at the next.
TEST_F(EngineStateTest, AManualCrossfadeTellsAStreamOutputTheTrackThatPlays) {
    settings.crossfade = {true, 1.0};
    engine->applySettings(settings);
    const auto queued = testutil::generatedFile({"crossfade-stream-queued", 96000, 24, 2, 0.5});
    const auto chosen = testutil::generatedFile({"crossfade-stream-chosen", 96000, 24, 2, 3.0});
    const auto later = testutil::generatedFile({"crossfade-stream-later", 96000, 24, 2, 0.5});
    open();
    ASSERT_EQ(pull(9600), 9600u);
    ASSERT_TRUE(engine->queueNext(queued));
    engine->waitIdle();
    const auto next = [&] {
        std::lock_guard lock(probe.renderMutex);
        const auto track = probe.source ? probe.source->nextStreamTrack() : std::nullopt;
        return track ? track->file : std::filesystem::path();
    };
    ASSERT_EQ(next(), queued);
    engine->crossfadeTo(chosen);
    engine->waitIdle();
    EXPECT_EQ(next(), chosen) << "at the crossfade's seam";
    ASSERT_GT(pull(96000), 0u); // through the fade
    engine->waitIdle();
    ASSERT_EQ(engine->snapshot().file, chosen);
    ASSERT_TRUE(engine->queueNext(later));
    engine->waitIdle();
    EXPECT_EQ(next(), later) << "at the seam after it";
}

TEST_F(EngineStateTest, AManualChangeDuringACrossfadeFadesOutWhatPlaysWithoutReopening) {
    settings.crossfade = {true, 1.0};
    engine->applySettings(settings);
    const auto second = testutil::generatedFile({"crossfade-second-24-96k", 96000, 24, 2, 2.0});
    const auto third = testutil::generatedFile({"crossfade-third-24-96k", 96000, 24, 2, 0.5});
    open();
    ASSERT_EQ(pull(9600), 9600u);
    engine->crossfadeTo(second);
    engine->waitIdle();
    // Past the device ring's lead the fade into the second file plays when the third one is chosen.
    ASSERT_EQ(pull(48000), 48000u);
    // A slow decoder can put the second file's fade just past that pull. The Engine waits a second to hear it before
    // fading again, and this output renders nothing while the Engine waits.
    const auto heard = std::chrono::steady_clock::now() + 10s;
    while (engine->snapshot().position == 0 && std::chrono::steady_clock::now() < heard) pull(64);
    ASSERT_GT(engine->snapshot().position, 0u);
    engine->crossfadeTo(third);
    engine->waitIdle();
    auto s = engine->snapshot();
    EXPECT_EQ(s.file, third);
    EXPECT_EQ(s.position, 0u);
    size_t frames = 0;
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (engine->snapshot().state != PlayState::Stopped && std::chrono::steady_clock::now() < deadline) {
        frames += pull(4096);
        engine->waitIdle();
    }
    s = engine->snapshot();
    EXPECT_FALSE(s.error) << s.errorDetail;
    EXPECT_EQ(probe.opens, 1);
    EXPECT_EQ(s.transitions, 0u);
    // The third file whole, after what the mix still had to play.
    EXPECT_GT(frames, 48000u);
    EXPECT_LT(frames, 48000u + 96000u + 96000u / 2);
}

// Without crossfade a manual change opens the file as usual, on the device already open in its format.
TEST_F(EngineStateTest, AManualChangeWithoutCrossfadeOpensTheFileOnTheOpenDevice) {
    open();
    ASSERT_EQ(pull(9600), 9600u);
    const auto next = testutil::generatedFile({"crossfade-manual-24-96k", 96000, 24, 2, 0.5});
    engine->crossfadeTo(next);
    engine->waitIdle();
    const auto s = engine->snapshot();
    EXPECT_EQ(s.file, next);
    EXPECT_EQ(s.state, PlayState::Playing);
    EXPECT_EQ(s.position, 0u);
    EXPECT_EQ(s.transitions, 0u);
    EXPECT_EQ(probe.opens, 1);
}

// The player supports 16/24-bit sources only; other depths are reported and never reach the device.
TEST_F(EngineStateTest, OtherBitDepthsAreRefusedWithoutOpeningTheDevice) {
    for (const auto& spec :
         {testaudio::GenSpec{"refused-20-48k", 48000, 20, 2, 0.2}, testaudio::GenSpec{"refused-32-48k", 48000, 32, 2, 0.2}}) {
        engine->openAndPlay(testutil::generatedFile(spec));
        engine->waitIdle();
        const auto s = engine->snapshot();
        EXPECT_EQ(s.state, PlayState::Stopped) << spec.name;
        EXPECT_EQ(s.error, ErrorCode::UnsupportedStream) << spec.name;
    }
    EXPECT_EQ(probe.opens, 0);
}

TEST_F(EngineStateTest, StopClearsOutputAndNextPlayStartsAtZero) {
    open();
    ASSERT_EQ(pull(100), 100u);
    engine->stop();
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().position, 0u);
    EXPECT_FALSE(engine->snapshot().bitPerfect());
    EXPECT_EQ(probe.source, nullptr);
    engine->play();
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().position, 0u);
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
}

TEST_F(EngineStateTest, SeekWhilePausedKeepsPausedState) {
    open();
    engine->pause();
    engine->seek(12345);
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().state, PlayState::Paused);
    EXPECT_EQ(engine->snapshot().position, 12345u);
    EXPECT_EQ(probe.starts, 1);
    engine->play();
    engine->waitIdle();
    ASSERT_EQ(pull(7), 7u);
    EXPECT_EQ(engine->snapshot().position, 12352u);
}

TEST_F(EngineStateTest, SeekWhileStoppedIsUsedByNextPlay) {
    engine->load(testutil::testFile("24-96k"));
    engine->seek(54321);
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().position, 54321u);
    EXPECT_EQ(probe.opens, 0);
    engine->play();
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().position, 54321u);
}

TEST_F(EngineStateTest, SeekPastEndRestartsAtBeginning) {
    open();
    engine->seek(192000);
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().position, 0u);
    EXPECT_FALSE(engine->snapshot().error);
}

TEST_F(EngineStateTest, NaturalEndResetsPositionAndClosesOutput) {
    open();
    size_t frames = 0;
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (engine->snapshot().state != PlayState::Stopped && std::chrono::steady_clock::now() < deadline) {
        frames += pull(4096);
        engine->waitIdle();
    }
    EXPECT_EQ(frames, 192000u);
    ASSERT_TRUE(engine->waitForState(PlayState::Stopped, 2s));
    EXPECT_EQ(engine->snapshot().position, 0u);
    EXPECT_FALSE(engine->snapshot().output);
    EXPECT_FALSE(engine->snapshot().error);
    EXPECT_EQ(probe.source, nullptr);
}

TEST_F(EngineStateTest, InactiveBackendSettingsDoNotRestartPlayback) {
    open();
    settings.asio.bufferSize = 512;
    settings.ks.packetCount = 8;
    settings.language = "en-US";
    engine->applySettings(settings);
    engine->waitIdle();
    EXPECT_EQ(probe.opens, 1);
    EXPECT_EQ(probe.creations, 1);
}

TEST_F(EngineStateTest, ATrackGainAndTheVolumeShowAsProcessedAndZeroStaysBitPerfect) {
    const auto plan = [&] { return engine->snapshot().plan.value_or(OutputPlan{}); };
    engine->openAndPlay(testutil::testFile("24-96k"), -6.5);
    engine->waitIdle();
    EXPECT_EQ(plan().gainDb, -6.5);
    EXPECT_EQ(plan().state, PipelineState::Processed);
    ASSERT_EQ(pull(4096), 4096u);
    engine->openAndPlay(testutil::testFile("24-96k"), 0.0);
    engine->waitIdle();
    EXPECT_EQ(plan().state, PipelineState::BitPerfect);
    // Software volume below 0 dB processes; Fixed leaves its value unused.
    settings.volume = {VolumeMode::Software, -20.0, false};
    engine->applySettings(settings);
    engine->waitIdle();
    EXPECT_EQ(plan().volumeDb, -20.0);
    EXPECT_EQ(plan().state, PipelineState::Processed);
    settings.volume.muted = true;
    engine->applySettings(settings);
    engine->waitIdle();
    EXPECT_TRUE(plan().muted);
    settings.volume.mode = VolumeMode::Fixed;
    engine->applySettings(settings);
    engine->waitIdle();
    EXPECT_EQ(plan().state, PipelineState::BitPerfect);
    ASSERT_EQ(pull(4096), 4096u);
}

TEST_F(EngineStateTest, TheDspChainChangesThePathWithoutReopeningAndStaysBitPerfectWhileFlat) {
    open();
    const auto plan = [&] { return engine->snapshot().plan.value_or(OutputPlan{}); };
    ASSERT_EQ(plan().state, PipelineState::BitPerfect);
    // On, but every band at 0 dB: nothing changes the signal.
    settings.eq.enabled = true;
    engine->applySettings(settings);
    engine->waitIdle();
    EXPECT_TRUE(plan().dsp.empty());
    EXPECT_EQ(plan().state, PipelineState::BitPerfect);
    settings.eq.bands[2].gainDb = -4.5;
    engine->applySettings(settings);
    engine->waitIdle();
    EXPECT_EQ(plan().dsp, std::vector{DspNode::Eq});
    EXPECT_EQ(plan().state, PipelineState::Processed);
    ASSERT_EQ(pull(4096), 4096u);
    // Crossfeed joins in the order set; the path lists both.
    settings.crossfeed.enabled = true;
    settings.dspOrder = {DspNode::Crossfeed, DspNode::Eq, DspNode::Convolution};
    engine->applySettings(settings);
    engine->waitIdle();
    EXPECT_EQ(plan().dsp, (std::vector{DspNode::Crossfeed, DspNode::Eq}));
    ASSERT_EQ(pull(4096), 4096u);
    // A response that cannot be read leaves convolution off rather than stopping playback.
    settings.convolution = {true, "C:/no such folder/room.wav"};
    engine->applySettings(settings);
    engine->waitIdle();
    EXPECT_EQ(plan().dsp, (std::vector{DspNode::Crossfeed, DspNode::Eq}));
    settings.eq.enabled = false;
    settings.crossfeed.enabled = false;
    engine->applySettings(settings);
    engine->waitIdle();
    EXPECT_EQ(plan().state, PipelineState::BitPerfect);
    // The device stays open and playback goes on.
    EXPECT_EQ(probe.opens, 1);
    EXPECT_EQ(probe.creations, 1);
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
}

TEST_F(EngineStateTest, BackendSwitchRecreatesOutputAtCurrentPosition) {
    open();
    ASSERT_EQ(pull(23), 23u);
    settings.backend = Backend::Ks;
    engine->applySettings(settings);
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().backend, Backend::Ks);
    EXPECT_EQ(engine->snapshot().position, 23u);
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
    EXPECT_EQ(probe.creations, 2);
}

TEST_F(EngineStateTest, BackendSwitchPreservesPausedPosition) {
    open();
    ASSERT_EQ(pull(23), 23u);
    engine->pause();
    engine->waitIdle();
    settings.backend = Backend::Ks;
    engine->applySettings(settings);
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().backend, Backend::Ks);
    EXPECT_EQ(engine->snapshot().position, 23u);
    EXPECT_EQ(engine->snapshot().state, PlayState::Paused);
    EXPECT_EQ(probe.creations, 2);
}

TEST_F(EngineStateTest, AsynchronousDeviceLossPausesAndPlayRecovers) {
    open();
    ASSERT_EQ(pull(41), 41u);
    output->fail(ErrorCode::DeviceLost);
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().state, PlayState::Paused);
    EXPECT_EQ(engine->snapshot().error, ErrorCode::DeviceLost);
    EXPECT_EQ(engine->snapshot().position, 41u);
    EXPECT_FALSE(engine->snapshot().output);
    engine->play();
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
    EXPECT_FALSE(engine->snapshot().error);
    EXPECT_EQ(engine->snapshot().position, 41u);
    EXPECT_EQ(probe.creations, 2);
}

TEST_F(EngineStateTest, DriverRestartPreservesPositionAndState) {
    open();
    ASSERT_EQ(pull(29), 29u);
    engine->pause();
    engine->waitIdle();
    output->restart();
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().state, PlayState::Paused);
    EXPECT_EQ(engine->snapshot().position, 29u);
    EXPECT_EQ(probe.creations, 2);
}

TEST_F(EngineStateTest, ADeviceLostDuringASeekPausesWithItsError) {
    open();
    ASSERT_EQ(pull(100), 100u);
    const auto original = decoderOpener();
    const ScopeExit restore([&] { setDecoderOpenerForTest(original); });
    std::atomic<bool> failed = false;
    setDecoderOpenerForTest([&](const std::filesystem::path& file, AudioFormat format) {
        if (!failed.exchange(true)) output->fail(ErrorCode::DeviceLost);
        return original(file, format);
    });
    engine->seek(48000);
    engine->waitIdle();
    engine->waitIdle();
    EXPECT_TRUE(failed);
    EXPECT_EQ(engine->snapshot().state, PlayState::Paused);
    EXPECT_EQ(engine->snapshot().error, ErrorCode::DeviceLost);
}

TEST_F(EngineStateTest, ADriverResetDuringASeekOpensTheDeviceAgain) {
    open();
    ASSERT_EQ(pull(100), 100u);
    const auto original = decoderOpener();
    const ScopeExit restore([&] { setDecoderOpenerForTest(original); });
    std::atomic<bool> restarted = false;
    setDecoderOpenerForTest([&](const std::filesystem::path& file, AudioFormat format) {
        if (!restarted.exchange(true)) output->restart();
        return original(file, format);
    });
    engine->seek(48000);
    engine->waitIdle();
    engine->waitIdle();
    EXPECT_TRUE(restarted);
    EXPECT_EQ(probe.creations, 2);
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
}

TEST_F(EngineStateTest, TheEndOfATrackWaitsForTheDevicesBuffer) {
    keepDeviceWhenPaused();
    probe.bufferFrames = 96000;
    open();
    ASSERT_EQ(pull(192000), 192000u);
    const auto ends = engine->snapshot().trackEnds;
    {
        std::lock_guard lock(probe.renderMutex);
        std::vector<uint8_t> buffer(size_t(256) * probe.format.bytesPerFrame());
        EXPECT_EQ(probe.source->render(buffer.data(), 256), 0u);
    }
    std::this_thread::sleep_for(200ms);
    EXPECT_EQ(probe.closes, 0);
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
    EXPECT_FALSE(engine->queueNext(testutil::testFile("24-96k")));
    engine->pause();
    std::this_thread::sleep_for(1200ms);
    EXPECT_EQ(engine->snapshot().trackEnds, ends);
    EXPECT_EQ(engine->snapshot().state, PlayState::Paused);
    engine->play();
    EXPECT_TRUE(engine->waitForState(PlayState::Stopped, 3s));
    EXPECT_EQ(engine->snapshot().trackEnds, ends + 1);
}

TEST_F(EngineStateTest, ATrackPausedInItsLastBufferEndsWhenPlayedAfterTheDeviceWasReleased) {
    probe.bufferFrames = 96000;
    open();
    ASSERT_EQ(pull(192000), 192000u);
    const auto ends = engine->snapshot().trackEnds;
    {
        std::lock_guard lock(probe.renderMutex);
        std::vector<uint8_t> buffer(size_t(256) * probe.format.bytesPerFrame());
        EXPECT_EQ(probe.source->render(buffer.data(), 256), 0u);
    }
    engine->pause();
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (engine->snapshot().output && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(20ms);
    ASSERT_FALSE(engine->snapshot().output);
    EXPECT_EQ(engine->snapshot().state, PlayState::Paused);
    EXPECT_EQ(engine->snapshot().trackEnds, ends);
    engine->play();
    EXPECT_TRUE(engine->waitForState(PlayState::Stopped, 3s));
    EXPECT_EQ(engine->snapshot().trackEnds, ends + 1);
}

TEST_F(EngineStateTest, QueuedOldSessionErrorDoesNotAffectNewSession) {
    open();
    engine->stop();
    output->fail(ErrorCode::DeviceLost);
    engine->openAndPlay(testutil::testFile("16-44.1k"));
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
    EXPECT_FALSE(engine->snapshot().error);
    ASSERT_TRUE(engine->snapshot().source);
    EXPECT_EQ(engine->snapshot().source->bitsPerSample, 16u);
}

TEST_F(EngineStateTest, DeviceBusyOnOpenPausesAndAllowsRetry) {
    probe.openError = ErrorCode::DeviceInUse;
    open();
    EXPECT_EQ(engine->snapshot().state, PlayState::Paused);
    EXPECT_EQ(engine->snapshot().error, ErrorCode::DeviceInUse);
    probe.openError.reset();
    engine->play();
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
    EXPECT_FALSE(engine->snapshot().error);
}

TEST_F(EngineStateTest, UnsupportedFormatNeverOpensDevice) {
    probe.accepts = false;
    open();
    EXPECT_EQ(probe.opens, 0);
    EXPECT_EQ(engine->snapshot().error, ErrorCode::FormatNotSupported);
    EXPECT_EQ(engine->snapshot().state, PlayState::Stopped);
}

TEST_F(EngineStateTest, UnsupportedFormatFailsWithoutSubstitutingADecoder) {
    open();
    EXPECT_EQ(engine->snapshot().format, AudioFormat::Flac);
    const auto wav = testutil::tempDir() / "engine-input.flac"; // the extension is ignored
    std::ofstream(wav, std::ios::binary | std::ios::trunc) << std::string("RIFF\x04\0\0\0WAVEfmt ", 16);
    EXPECT_FALSE(engine->queueNext(wav));
    engine->openAndPlay(wav);
    engine->waitIdle();
    const auto snapshot = engine->snapshot();
    EXPECT_EQ(snapshot.state, PlayState::Stopped);
    EXPECT_EQ(snapshot.error, ErrorCode::DecodeFailed);
    EXPECT_EQ(snapshot.format, AudioFormat::Wav);
    EXPECT_FALSE(snapshot.source);
    EXPECT_FALSE(snapshot.output);
}

TEST_F(EngineStateTest, MissingNewFileDoesNotPublishPreviousTrackMetadata) {
    open();
    const auto missing = testutil::tempDir() / "missing-engine-input.flac";
    engine->openAndPlay(missing);
    engine->waitIdle();
    const auto snapshot = engine->snapshot();
    EXPECT_EQ(snapshot.state, PlayState::Stopped);
    EXPECT_EQ(snapshot.error, ErrorCode::FileOpen);
    EXPECT_EQ(snapshot.file, missing);
    EXPECT_FALSE(snapshot.source);
    EXPECT_EQ(snapshot.total, 0u);
    EXPECT_FALSE(snapshot.output);
}

TEST_F(EngineStateTest, StartFailureIsPublishedAndSessionIsClosed) {
    probe.startError = ErrorCode::DeviceLost;
    open();
    EXPECT_EQ(engine->snapshot().error, ErrorCode::DeviceLost);
    EXPECT_EQ(engine->snapshot().state, PlayState::Paused);
    EXPECT_EQ(probe.source, nullptr);
    probe.startError.reset();
    engine->play();
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
    EXPECT_FALSE(engine->snapshot().error);
}

TEST_F(EngineStateTest, UnexpectedCommandExceptionIsPublished) {
    probe.unexpectedStartError = true;
    open();
    EXPECT_EQ(engine->snapshot().error, ErrorCode::Other);
    EXPECT_EQ(engine->snapshot().state, PlayState::Stopped);
    EXPECT_EQ(probe.source, nullptr);
}

// The control thread's work between commands (following the output, transitions, buffering) fails as a command does,
// instead of ending the program.
TEST_F(EngineStateTest, ExceptionBetweenCommandsIsPublished) {
    open();
    ASSERT_EQ(engine->snapshot().state, PlayState::Playing);
    probe.statusFails = true;
    ASSERT_TRUE(engine->waitForState(PlayState::Stopped, 2s));
    probe.statusFails = false;
    const auto failed = engine->snapshot();
    EXPECT_EQ(failed.error, ErrorCode::Other);
    EXPECT_NE(failed.errorDetail.find("injected status failure"), std::string::npos) << failed.errorDetail;
    EXPECT_EQ(probe.source, nullptr);
    engine->play();
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
}

// A driver can take half a second to stop, which a play soon after a pause would wait for.
TEST_F(EngineStateTest, APausedDeviceStopsOnlyAfterAWhile) {
    keepDeviceWhenPaused();
    open();
    ASSERT_EQ(pull(100), 100u);
    engine->pause();
    engine->waitIdle();
    EXPECT_EQ(pull(100), 0u); // silence, the position held
    EXPECT_EQ(probe.pauses, 0);
    const auto stopped = std::chrono::steady_clock::now() + 5s;
    while (probe.pauses == 0 && std::chrono::steady_clock::now() < stopped) std::this_thread::sleep_for(10ms);
    EXPECT_EQ(probe.pauses, 1);
    EXPECT_EQ(engine->snapshot().position, 100u);
    engine->play();
    engine->waitIdle();
    EXPECT_EQ(probe.starts, 2);
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
}

TEST_F(EngineStateTest, ResumeFailureIsPublished) {
    keepDeviceWhenPaused();
    open();
    engine->pause();
    engine->waitIdle();
    const auto stopped = std::chrono::steady_clock::now() + 5s;
    while (probe.pauses == 0 && std::chrono::steady_clock::now() < stopped) std::this_thread::sleep_for(10ms);
    ASSERT_EQ(probe.pauses, 1);
    probe.startError = ErrorCode::DeviceLost;
    engine->play();
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().error, ErrorCode::DeviceLost);
    EXPECT_FALSE(engine->snapshot().output);
}

TEST_F(EngineStateTest, PauseFailureIsPublished) {
    keepDeviceWhenPaused();
    open();
    probe.pauseError = ErrorCode::DeviceLost;
    engine->pause();
    const auto failed = std::chrono::steady_clock::now() + 5s;
    while (!engine->snapshot().error && std::chrono::steady_clock::now() < failed) std::this_thread::sleep_for(10ms);
    EXPECT_EQ(engine->snapshot().error, ErrorCode::DeviceLost);
    EXPECT_EQ(probe.source, nullptr);
}

TEST_F(EngineStateTest, ListenerMayReadSnapshotAndCanBeRemoved) {
    std::atomic<int> notifications = 0;
    engine->setListener([&] {
        EXPECT_GT(engine->snapshot().revision, 0u);
        ++notifications;
    });
    open();
    ASSERT_EQ(awaitMd5(*engine, Md5State::Verified), Md5State::Verified); // the MD5 result is published too
    const int beforePause = notifications.load();
    EXPECT_GE(beforePause, 2);
    engine->pause();
    engine->waitIdle();
    EXPECT_EQ(notifications.load(), beforePause + 1);
    engine->setListener({});
    engine->stop();
    engine->waitIdle();
    EXPECT_EQ(notifications.load(), beforePause + 1);
}

TEST_F(EngineStateTest, DestructionClosesActiveSession) {
    open();
    engine.reset();
    EXPECT_EQ(probe.source, nullptr);
    EXPECT_GT(probe.closes, 0);
}

TEST_F(EngineStateTest, BytesAfterTheLastFlacFramePlayTheTrackToItsEndWithoutAnError) {
    engine->openAndPlay(testutil::testFile("trailing"));
    engine->waitIdle();
    size_t frames = 0;
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (engine->snapshot().state != PlayState::Stopped && std::chrono::steady_clock::now() < deadline) {
        frames += pull(4096);
        engine->waitIdle();
    }
    EXPECT_EQ(frames, 192000u);
    ASSERT_TRUE(engine->waitForState(PlayState::Stopped, 2s));
    EXPECT_FALSE(engine->snapshot().error);
}

TEST_F(EngineStateTest, TruncatedAudioPublishesDecodeFailureAndNextFileRecovers) {
    engine->openAndPlay(testutil::testFile("truncated"));
    engine->waitIdle();
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (engine->snapshot().state != PlayState::Stopped && std::chrono::steady_clock::now() < deadline) {
        pull(4096);
        engine->waitIdle();
    }
    ASSERT_TRUE(engine->waitForState(PlayState::Stopped, 2s));
    EXPECT_EQ(engine->snapshot().error, ErrorCode::DecodeFailed);
    EXPECT_FALSE(engine->snapshot().output);
    open();
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
    EXPECT_FALSE(engine->snapshot().error);
}

TEST_F(EngineStateTest, LostSourcePausesWithoutEndingTheTrackAndRetriesAtTheSavedPosition) {
    const auto file = testutil::tempDir() / "interrupted-source.flac";
    std::filesystem::copy_file(testutil::testFile("16-44.1k"), file, std::filesystem::copy_options::overwrite_existing);
    const auto info = openDecoder(file)->info();
    const auto original = decoderOpener();
    const ScopeExit restore([&] { setDecoderOpenerForTest(original); });
    auto interrupt = std::make_shared<std::atomic<bool>>(false);
    class Source final : public IDecoder {
    public:
        Source(SourceInfo info, std::filesystem::path path, std::shared_ptr<std::atomic<bool>> interrupt)
            : info_(info), path_(std::move(path)), interrupt_(std::move(interrupt)) {
            info_.totalFrames = uint64_t(44100) * 60;
        }
        const SourceInfo& info() const override { return info_; }
        size_t read(int32_t* dst, size_t frames) override {
            if (interrupt_->load()) {
                std::filesystem::remove(path_);
                throw Error(ErrorCode::DecodeFailed, "injected source interruption");
            }
            const auto count = size_t(std::min<uint64_t>(frames, info_.totalFrames - position_));
            std::fill_n(dst, count * info_.channels, 0);
            position_ += count;
            return count;
        }
        void seek(uint64_t frame) override { position_ = frame; }

    private:
        SourceInfo info_;
        std::filesystem::path path_;
        std::shared_ptr<std::atomic<bool>> interrupt_;
        uint64_t position_ = 0;
    };
    setDecoderOpenerForTest(
        [=](const std::filesystem::path& path, AudioFormat) { return std::make_unique<Source>(info, path, interrupt); });
    engine->openAndPlay(file);
    engine->waitIdle();
    ASSERT_EQ(engine->snapshot().state, PlayState::Playing);
    const auto ends = engine->snapshot().trackEnds;
    interrupt->store(true);
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (engine->snapshot().state == PlayState::Playing && std::chrono::steady_clock::now() < deadline) {
        pull(8192);
        std::this_thread::sleep_for(1ms);
    }
    engine->waitIdle();
    const auto paused = engine->snapshot();
    ASSERT_EQ(paused.state, PlayState::Paused);
    EXPECT_FALSE(std::filesystem::exists(file));
    EXPECT_EQ(paused.trackEnds, ends);
    EXPECT_GT(paused.position, 0u);
    EXPECT_NE(paused.errorDetail.find("Source unavailable"), std::string::npos);
    engine->play();
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().state, PlayState::Paused);
    EXPECT_EQ(engine->snapshot().position, paused.position);
    EXPECT_EQ(engine->snapshot().trackEnds, ends);
    std::filesystem::copy_file(testutil::testFile("16-44.1k"), file);
    interrupt->store(false);
    engine->play();
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
    EXPECT_EQ(engine->snapshot().position, paused.position);
    EXPECT_FALSE(engine->snapshot().error);
    engine->stop();
    engine->waitIdle();
}

ScopeExit<std::function<void()>> failsAfter(const std::filesystem::path& failing, uint64_t frames) {
    const auto original = decoderOpener();
    class Source final : public IDecoder {
    public:
        Source(std::unique_ptr<IDecoder> inner, uint64_t frames)
            : inner_(std::move(inner)), info_(inner_->info()), left_(frames) {
            info_.totalFrames = uint64_t(info_.sampleRate) * 60;
        }
        const SourceInfo& info() const override { return info_; }
        size_t read(int32_t* dst, size_t frames) override {
            if (!left_) throw Error(ErrorCode::DecodeFailed, "injected read error");
            const auto count = size_t(std::min<uint64_t>(frames, left_));
            std::fill_n(dst, count * info_.channels, 0);
            left_ -= count;
            return count;
        }
        void seek(uint64_t) override {}

    private:
        std::unique_ptr<IDecoder> inner_;
        SourceInfo info_;
        uint64_t left_;
    };
    setDecoderOpenerForTest([=](const std::filesystem::path& path, AudioFormat format) -> std::unique_ptr<IDecoder> {
        auto opened = original(path, format);
        if (path != failing) return opened;
        return std::make_unique<Source>(std::move(opened), frames);
    });
    return ScopeExit<std::function<void()>>([=] { setDecoderOpenerForTest(original); });
}

TEST_F(EngineStateTest, WhatWasDecodedBeforeAReadErrorPlaysAndTheErrorIsTheFilesOwn) {
    const auto good = testutil::generatedFile({"read-error-good", 48000, 16, 2, 2.0});
    const auto bad = testutil::generatedFile({"read-error-bad", 48000, 16, 2, 0.5});
    for (const bool alone : {true, false}) {
        const auto restore = failsAfter(bad, alone ? 3 * 48000 : 0);
        engine->openAndPlay(alone ? bad : good);
        engine->waitIdle();
        const auto before = engine->snapshot();
        if (!alone) ASSERT_TRUE(engine->queueNext(bad));
        size_t frames = 0;
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (engine->snapshot().state == PlayState::Playing && std::chrono::steady_clock::now() < deadline) {
            frames += pull(4096);
            engine->waitIdle();
        }
        const auto after = engine->snapshot();
        EXPECT_EQ(frames, alone ? 3u * 48000 : 2u * 48000);
        EXPECT_EQ(after.state, PlayState::Stopped);
        EXPECT_EQ(after.error, ErrorCode::DecodeFailed);
        EXPECT_EQ(after.file, bad);
        EXPECT_EQ(after.transitions, before.transitions + !alone);
        EXPECT_EQ(after.trackEnds, before.trackEnds + 1);
    }
}

TEST_F(EngineStateTest, APausedFileThatCannotBeReadOnStaysPausedUntilItPlays) {
    const auto bad = testutil::generatedFile({"read-error-bad", 48000, 16, 2, 0.5});
    const auto restore = failsAfter(bad, 24000);
    engine->openAndPlay(bad);
    engine->waitIdle();
    engine->pause();
    engine->waitIdle();
    const auto ends = engine->snapshot().trackEnds;
    {
        std::lock_guard lock(probe.renderMutex);
        std::vector<uint8_t> silence(size_t{4096} * probe.format.bytesPerFrame());
        for (int i = 0; i < 5; ++i) probe.source->render(silence.data(), 4096);
    }
    std::this_thread::sleep_for(200ms);
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().state, PlayState::Paused);
    EXPECT_EQ(engine->snapshot().trackEnds, ends);
    engine->play();
    engine->waitIdle();
    pull(48000);
    ASSERT_TRUE(engine->waitForState(PlayState::Stopped, 2s));
    EXPECT_EQ(engine->snapshot().error, ErrorCode::DecodeFailed);
}

TEST_F(EngineStateTest, AFileAlreadyDecodingIsNotWithdrawnFromTheQueue) {
    const auto file = testutil::generatedFile({"withdraw-16-48k", 48000, 16, 2, 0.5});
    engine->openAndPlay(file);
    engine->waitIdle();
    ASSERT_TRUE(engine->queueNext(file));
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!engine->snapshot().nextSlotFree && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(5ms);
        engine->waitIdle();
    }
    ASSERT_TRUE(engine->snapshot().nextSlotFree);
    ASSERT_EQ(engine->snapshot().queuedFiles, 1u);
    EXPECT_FALSE(engine->clearNext());
}

TEST_F(EngineStateTest, WhatIsQueuedBehindAManualCrossfadeKeepsItsPlaceAndItsKey) {
    settings.crossfade = {true, 0.2};
    engine->applySettings(settings);
    const auto make = [](const char* name) { return testutil::generatedFile({name, 48000, 16, 2, 1.0}); };
    const auto first = make("seams-first"), taken = make("seams-taken"), chosen = make("seams-chosen"), last = make("seams-last");
    const auto key = [&](const std::filesystem::path& file) {
        engine->openAndPlay(file);
        engine->waitIdle();
        pull(4800);
        RenderedPoint point;
        EXPECT_TRUE(probe.source->renderedPoint(point));
        return point.track;
    };
    const auto chosenKey = key(chosen), lastKey = key(last);
    engine->openAndPlay(first);
    engine->waitIdle();
    ASSERT_TRUE(engine->queueNext(taken));
    ASSERT_EQ(pull(48000 - 9600 - 2400), 48000u - 9600 - 2400);
    std::this_thread::sleep_for(300ms);
    engine->crossfadeTo(chosen);
    ASSERT_TRUE(engine->queueNext(last));
    std::vector<uint64_t> keys;
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (engine->snapshot().state == PlayState::Playing && std::chrono::steady_clock::now() < deadline) {
        pull(480);
        engine->waitIdle();
        RenderedPoint point;
        if (probe.source && probe.source->renderedPoint(point) && (keys.empty() || keys.back() != point.track))
            keys.push_back(point.track);
        const auto s = engine->snapshot();
        if (keys.size() < 4 && std::ranges::find(keys, lastKey) == keys.end()) EXPECT_EQ(s.file, chosen);
    }
    ASSERT_GE(keys.size(), 2u);
    EXPECT_EQ(keys[keys.size() - 2], chosenKey);
    EXPECT_EQ(keys.back(), lastKey);
    EXPECT_EQ(engine->snapshot().file, last);
}

// A file played again is measured again, as the link it is read over may have changed since; only a seek in the play
// that measured it keeps that rate.
#if defined(_WIN32)
TEST_F(EngineStateTest, AShareFilePlayedAgainIsMeasuredAgain) {
    const testaudio::GenSpec spec{"share-measured", 192000, 24, 2, 3.0};
    const auto local = std::filesystem::absolute(testutil::tempDir() / "share-measured.wav");
    testaudio::writeWav(local, testaudio::makeSignal(spec), spec.sampleRate, spec.bits, spec.channels);
    // The same file through the administrative share of its drive, a network path the Engine measures.
    const auto text = local.wstring();
    if (text.size() < 3 || text[1] != L':') GTEST_SKIP() << "not on a drive letter";
    const std::filesystem::path shared = L"\\\\localhost\\" + text.substr(0, 1) + L"$" + text.substr(2);
    std::error_code error;
    if (!std::filesystem::exists(shared, error)) GTEST_SKIP() << "no administrative share";
    const auto directory = testutil::tempDir() / "measure-log";
    std::filesystem::remove_all(directory);
    log::init(directory, "measure");
    const ScopeExit restoreLog([] { log::init(testutil::tempDir() / "log-after-tests", "test"); });
    for (int play = 0; play < 2; ++play) {
        engine->openAndPlay(shared);
        engine->waitIdle();
        engine->stop();
        engine->waitIdle();
    }
    size_t measured = 0;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        std::ifstream lines(entry.path());
        for (std::string line; std::getline(lines, line);)
            if (line.find(" reads at ") != std::string::npos && line.find("as measured when it started") == std::string::npos)
                ++measured;
    }
    EXPECT_EQ(measured, 2u);
}
#endif

// A share that stops answering holds reads rather than failing them; the device then underruns on every render until
// it answers again, a minute on the owner's NAS (OP-R21), which logged a line every 60 ms.
TEST_F(EngineStateTest, AStalledSourceLogsItsUnderrunsAtMostOnceASecond) {
    const auto directory = testutil::tempDir() / "underrun-log";
    std::filesystem::remove_all(directory);
    log::init(directory, "underruns");
    const ScopeExit restoreLog([] { log::init(testutil::tempDir() / "log-after-tests", "test"); });
    const auto file = testutil::testFile("16-44.1k");
    const auto info = openDecoder(file)->info();
    const auto original = decoderOpener();
    const ScopeExit restore([&] { setDecoderOpenerForTest(original); });
    auto stalled = std::make_shared<std::atomic<bool>>(false);
    const ScopeExit release([&] {
        stalled->store(false);
        engine.reset();
    });
    class Source final : public IDecoder {
    public:
        Source(SourceInfo info, std::shared_ptr<std::atomic<bool>> stalled) : info_(info), stalled_(std::move(stalled)) {
            info_.totalFrames = uint64_t(44100) * 600;
        }
        const SourceInfo& info() const override { return info_; }
        size_t read(int32_t* dst, size_t frames) override {
            while (stalled_->load()) std::this_thread::sleep_for(5ms);
            const auto count = size_t(std::min<uint64_t>(frames, info_.totalFrames - position_));
            std::fill_n(dst, count * info_.channels, 0);
            position_ += count;
            return count;
        }
        void seek(uint64_t frame) override { position_ = frame; }

    private:
        SourceInfo info_;
        std::shared_ptr<std::atomic<bool>> stalled_;
        uint64_t position_ = 0;
    };
    setDecoderOpenerForTest([=](const std::filesystem::path&, AudioFormat) { return std::make_unique<Source>(info, stalled); });
    engine->openAndPlay(file);
    engine->waitIdle();
    ASSERT_EQ(engine->snapshot().state, PlayState::Playing);
    stalled->store(true);
    const auto stalledAt = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - stalledAt < 4s) pull(4096);
    engine->waitIdle();
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - stalledAt);
    EXPECT_GT(engine->snapshot().underruns, 100u);
    size_t lines = 0;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        std::ifstream text(entry.path());
        for (std::string line; std::getline(text, line);) lines += line.find("underrun(s)") != std::string::npos;
    }
    EXPECT_GE(lines, 1u);
    EXPECT_LE(lines, size_t(seconds.count()) + 1);
}

TEST_F(EngineStateTest, AStalledSourcePlaysOnForAsLongAsTheDecoderIsAhead) {
    const auto file = testutil::testFile("16-44.1k");
    const auto info = openDecoder(file)->info();
    const auto original = decoderOpener();
    const ScopeExit restore([&] { setDecoderOpenerForTest(original); });
    auto stalled = std::make_shared<std::atomic<bool>>(false);
    const ScopeExit release([&] {
        stalled->store(false);
        engine.reset();
    });
    class Source final : public IDecoder {
    public:
        Source(SourceInfo info, std::shared_ptr<std::atomic<bool>> stalled) : info_(info), stalled_(std::move(stalled)) {
            info_.totalFrames = uint64_t(info_.sampleRate) * 600;
        }
        const SourceInfo& info() const override { return info_; }
        size_t read(int32_t* dst, size_t frames) override {
            while (stalled_->load()) std::this_thread::sleep_for(5ms);
            const auto count = size_t(std::min<uint64_t>(frames, info_.totalFrames - position_));
            std::fill_n(dst, count * info_.channels, 0);
            position_ += count;
            return count;
        }
        void seek(uint64_t frame) override { position_ = frame; }

    private:
        SourceInfo info_;
        std::shared_ptr<std::atomic<bool>> stalled_;
        uint64_t position_ = 0;
    };
    setDecoderOpenerForTest([=](const std::filesystem::path&, AudioFormat) { return std::make_unique<Source>(info, stalled); });
    engine->openAndPlay(file);
    engine->waitIdle();
    ASSERT_EQ(engine->snapshot().state, PlayState::Playing);
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!engine->snapshot().ahead && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
    ASSERT_TRUE(engine->snapshot().ahead);
    stalled->store(true);
    const size_t request = 4096;
    size_t played = 0;
    for (size_t got = request; got == request;) played += got = pull(request);
    const double seconds = double(played) / info.sampleRate;
    RecordProperty("secondsPlayedOn", std::to_string(seconds));
    EXPECT_GE(seconds, double(timing(settings).predecodeSeconds));
    EXPECT_LT(seconds, double(timing(settings).predecodeSeconds) + 0.5);
}

TEST_F(EngineStateTest, DiscardPreloadsWithdrawsAnAlreadyDecodedSuccessor) {
    open();
    ASSERT_TRUE(engine->queueNext(testutil::generatedFile({"withdraw-next", 96000, 24, 2, 0.3})));
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!engine->snapshot().nextSlotFree && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
    ASSERT_TRUE(engine->snapshot().nextSlotFree);
    ASSERT_EQ(engine->snapshot().queuedFiles, 1u);
    ASSERT_EQ(pull(4096), 4096u);
    const auto before = engine->snapshot();
    engine->discardPreloads();
    const auto after = engine->snapshot();
    EXPECT_EQ(after.queuedFiles, 0u);
    EXPECT_EQ(after.file, before.file);
    EXPECT_EQ(after.position, before.position);
    EXPECT_EQ(after.state, PlayState::Playing);
    EXPECT_EQ(after.transitions, before.transitions);
    EXPECT_EQ(after.trackEnds, before.trackEnds);
}

TEST_F(EngineStateTest, DiscardPreloadsPreservesTheTrackThatJustBecameAudible) {
    open();
    const auto first = engine->snapshot();
    const auto next = testutil::generatedFile({"withdraw-audible", 96000, 24, 2, 0.3});
    ASSERT_TRUE(engine->queueNext(next));
    const auto waitDecoded = [&] {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (!engine->snapshot().nextSlotFree && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
        return engine->snapshot().nextSlotFree;
    };
    ASSERT_TRUE(waitDecoded());
    ASSERT_TRUE(engine->queueNext(testutil::generatedFile({"withdraw-future", 96000, 24, 2, 0.4})));
    ASSERT_EQ(pull(size_t(first.total)), first.total);
    ASSERT_TRUE(waitDecoded());
    ASSERT_EQ(pull(64), 64u);
    engine->discardPreloads();
    const auto current = engine->snapshot();
    EXPECT_EQ(current.file, next);
    EXPECT_EQ(current.position, 64u);
    EXPECT_EQ(current.queuedFiles, 0u);
    EXPECT_EQ(current.state, PlayState::Playing);
    EXPECT_EQ(current.transitions, first.transitions + 1);
}

// The restart that withdrawing a decoded successor takes can fail as any start can: the session ends as after any
// command that fails, its error shown, rather than the error reaching the caller and the Engine staying half open.
TEST_F(EngineStateTest, ARestartThatFailsWhileDiscardingPreloadsEndsTheSession) {
    open();
    const auto first = engine->snapshot();
    const auto waitDecoded = [&] {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (!engine->snapshot().nextSlotFree && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
        return engine->snapshot().nextSlotFree;
    };
    ASSERT_TRUE(engine->queueNext(testutil::generatedFile({"restart-fails-next", 96000, 24, 2, 0.3})));
    ASSERT_TRUE(waitDecoded());
    ASSERT_TRUE(engine->queueNext(testutil::generatedFile({"restart-fails-future", 96000, 24, 2, 0.4})));
    ASSERT_EQ(pull(size_t(first.total)), first.total);
    ASSERT_TRUE(waitDecoded());
    probe.startError = ErrorCode::DeviceLost;
    EXPECT_NO_THROW(engine->discardPreloads());
    const auto after = engine->snapshot();
    EXPECT_EQ(after.error, ErrorCode::DeviceLost);
    EXPECT_EQ(after.state, PlayState::Paused);
    EXPECT_EQ(after.queuedFiles, 0u);
    probe.startError.reset();
}

TEST_F(EngineStateTest, LoadingAnotherTrackClosesOutputAndResetsPosition) {
    open();
    ASSERT_EQ(pull(31), 31u);
    engine->load(testutil::testFile("16-44.1k"));
    engine->waitIdle();
    const auto snapshot = engine->snapshot();
    EXPECT_EQ(snapshot.state, PlayState::Stopped);
    EXPECT_EQ(snapshot.position, 0u);
    EXPECT_FALSE(snapshot.output);
    ASSERT_TRUE(snapshot.source);
    EXPECT_EQ(snapshot.source->bitsPerSample, 16u);
    EXPECT_EQ(probe.source, nullptr);
}

TEST_F(EngineStateTest, SettingsWhileStoppedPublishWithoutCreatingOutput) {
    settings.backend = Backend::Ks;
    engine->applySettings(settings);
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().backend, Backend::Ks);
    EXPECT_EQ(probe.creations, 0);
}

TEST_F(EngineStateTest, ActiveBackendConfigurationChangeRecreatesOutput) {
    open();
    ASSERT_EQ(pull(43), 43u);
    settings.wasapi.eventDriven = false;
    engine->applySettings(settings);
    engine->waitIdle();
    EXPECT_EQ(probe.creations, 2);
    EXPECT_EQ(engine->snapshot().position, 43u);
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
    engine->applySettings(settings);
    engine->waitIdle();
    EXPECT_EQ(probe.creations, 2);
}

TEST_F(EngineStateTest, FixedContainerCannotTruncateSource) {
    settings.wasapi.sampleType = SampleType::Int16;
    settings.convertWhenUnsupported = false;
    engine->applySettings(settings);
    open();
    EXPECT_EQ(probe.opens, 0);
    EXPECT_EQ(engine->snapshot().error, ErrorCode::FormatNotSupported);
}

TEST_F(EngineStateTest, ThrowingListenerDoesNotStopPlaybackOrControlThread) {
    engine->setListener([] { throw std::runtime_error("injected listener failure"); });
    open();
    EXPECT_EQ(engine->snapshot().state, PlayState::Playing);
    EXPECT_FALSE(engine->snapshot().error);
    engine->pause();
    engine->waitIdle();
    EXPECT_EQ(engine->snapshot().state, PlayState::Paused);
    engine->setListener({});
}

} // namespace
