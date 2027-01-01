// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <dlfcn.h>

#include <array>
#include <chrono>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "DsdFixture.h"
#include "Engine/PlaybackEngine.h"
#include "TestUtil.h"

using namespace camel;
using namespace camel::audio;
using namespace std::chrono_literals;

namespace {

using Hook = void (*)();

Hook hook(const char* name) {
    return reinterpret_cast<Hook>(dlsym(RTLD_DEFAULT, name));
}

class RealTime {
public:
    RealTime() { enter_(); }
    ~RealTime() { leave_(); }
    RealTime(const RealTime&) = delete;
    RealTime& operator=(const RealTime&) = delete;

    static bool checked() { return enter_ && leave_; }

private:
    static inline const Hook enter_ = hook("__rtsan_realtime_enter");
    static inline const Hook leave_ = hook("__rtsan_realtime_exit");
};

struct Device {
    DeviceFormat format;
    IRenderSource* source = nullptr;
    std::optional<uint32_t> onlyRate;
};

class HeldOutput final : public IOutput {
public:
    explicit HeldOutput(Device& device) : device_(device) {}
    bool supports(const DeviceFormat& f) override { return !device_.onlyRate || f.sampleRate == *device_.onlyRate; }
    void open(const DeviceFormat& format, IRenderSource* source) override {
        device_.format = format;
        device_.source = source;
    }
    void start() override {}
    void pause() override {}
    void close() override { device_.source = nullptr; }
    OutputStatus status() const override { return {"Real-time test output", 512, "No hardware"}; }

private:
    Device& device_;
};

class RealTimeThread : public ::testing::Test {
protected:
    void SetUp() override { ASSERT_TRUE(RealTime::checked()) << "run with the real-time sanitizer's library inserted"; }

    std::unique_ptr<PlaybackEngine> engine(const Settings& settings) {
        return std::make_unique<PlaybackEngine>(settings,
                                                [this](const Settings&) { return std::make_unique<HeldOutput>(device); });
    }

    size_t asTheDeviceDoes(size_t requests, const std::function<void(size_t)>& between = {}) {
        std::vector<uint8_t> buffer(kFrames * device.format.bytesPerFrame());
        size_t frames = 0;
        for (size_t request = 0; request < requests && device.source; ++request) {
            {
                const RealTime thread;
                frames += device.source->render(buffer.data(), kFrames);
                if (device.source->renderEnded()) break;
            }
            if (between) between(request);
            std::this_thread::sleep_for(1ms);
        }
        return frames;
    }

    static constexpr size_t kFrames = 512;
    Device device;
};

std::unique_ptr<std::array<char, 4096>> kept;
std::mutex held;

void allocateOnTheThread() {
    const RealTime thread;
    kept = std::make_unique<std::array<char, 4096>>();
}

void lockOnTheThread() {
    const RealTime thread;
    const std::lock_guard lock(held);
}

void readAFileOnTheThread() {
    const RealTime thread;
    std::ifstream(testutil::testFile("24-96k")).get();
}

} // namespace

TEST_F(RealTimeThread, DISABLED_AnAllocationALockAndAFileReadEachEndTheTest) {
    EXPECT_DEATH(allocateOnTheThread(), "RealtimeSanitizer");
    EXPECT_DEATH(lockOnTheThread(), "RealtimeSanitizer");
    EXPECT_DEATH(readAFileOnTheThread(), "RealtimeSanitizer");
}

TEST_F(RealTimeThread, DISABLED_AFileAsItIsToItsEnd) {
    const auto playing = engine({});
    playing->openAndPlay(testutil::testFile("24-96k"));
    playing->waitIdle();
    ASSERT_TRUE(device.source);
    EXPECT_EQ(asTheDeviceDoes(2000), 192000U);
}

TEST_F(RealTimeThread, DISABLED_ThroughTheResamplerAndTheVolume) {
    device.onlyRate = 48000;
    Settings settings;
    settings.volume = {VolumeMode::Software, -6.0, false};
    const auto playing = engine(settings);
    playing->openAndPlay(testutil::testFile("24-96k"));
    playing->waitIdle();
    ASSERT_TRUE(device.source);
    EXPECT_EQ(asTheDeviceDoes(2000), 96000U);
}

TEST_F(RealTimeThread, DISABLED_AcrossAChangeOfTrackAJumpAndAPause) {
    const auto playing = engine({});
    const auto next = testutil::generatedFile({"real-time-next-24-96k", 96000, 24, 2, 1.0});
    playing->openAndPlay(testutil::testFile("24-96k"));
    playing->waitIdle();
    ASSERT_TRUE(device.source);
    ASSERT_TRUE(playing->queueNext(next));
    const size_t frames = asTheDeviceDoes(3000, [&](size_t request) {
        if (request == 40) playing->seek(96000);
        if (request == 80) playing->pause();
        if (request == 120) playing->play();
    });
    EXPECT_GT(frames, 96000U);
}

TEST_F(RealTimeThread, DISABLED_DsdInItsPcmCarrier) {
    const auto file = testutil::tempDir() / "real-time-thread.dsf";
    const uint64_t frames = dsdfixture::kDsd64 / 8;
    dsdfixture::writeFile(file, dsdfixture::dsf(dsdfixture::rawDsd(frames, 2), {.channels = 2, .rate = dsdfixture::kDsd64}));
    const auto playing = engine({});
    playing->openAndPlay(file);
    playing->waitIdle();
    ASSERT_TRUE(device.source);
    ASSERT_EQ(device.format.sampleRate, dsdfixture::kDsd64 / 16);
    EXPECT_GE(asTheDeviceDoes(2000), frames / 2);
}
