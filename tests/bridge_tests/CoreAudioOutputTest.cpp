// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#if defined(__APPLE__)
#include <gtest/gtest.h>

#include <CoreAudio/CoreAudio.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>

#include "OutputBridge/CoreAudioOutput.h"
#include "OutputBridge/DeviceTime.h"
#include "OutputBridge/DeviceWatcher.h"

using namespace camel;
using namespace camel::audio;

namespace {

class FakeDevice {
public:
    FakeDevice() {
        const std::string sub = defaultCoreAudioDevice();
        if (sub.empty()) return;
        uid_ = "camel.test.aggregate." + std::to_string(getpid());
        CFStringRef subUid = CFStringCreateWithCString(nullptr, sub.c_str(), kCFStringEncodingUTF8);
        CFStringRef uid = CFStringCreateWithCString(nullptr, uid_.c_str(), kCFStringEncodingUTF8);
        const void* subKeys[] = {CFSTR(kAudioSubDeviceUIDKey)};
        const void* subValues[] = {subUid};
        CFDictionaryRef subDevice =
            CFDictionaryCreate(nullptr, subKeys, subValues, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFArrayRef subDevices = CFArrayCreate(nullptr, reinterpret_cast<const void**>(&subDevice), 1, &kCFTypeArrayCallBacks);
        int one = 1;
        CFNumberRef isPrivate = CFNumberCreate(nullptr, kCFNumberIntType, &one);
        const void* keys[] = {CFSTR(kAudioAggregateDeviceNameKey), CFSTR(kAudioAggregateDeviceUIDKey),
                              CFSTR(kAudioAggregateDeviceSubDeviceListKey), CFSTR(kAudioAggregateDeviceIsPrivateKey)};
        const void* values[] = {CFSTR("CamelPlayer test device"), uid, subDevices, isPrivate};
        CFDictionaryRef description =
            CFDictionaryCreate(nullptr, keys, values, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (AudioHardwareCreateAggregateDevice(description, &device_) != noErr) device_ = kAudioObjectUnknown;
        for (CFTypeRef ref : {CFTypeRef(description), CFTypeRef(isPrivate), CFTypeRef(subDevices), CFTypeRef(subDevice),
                              CFTypeRef(uid), CFTypeRef(subUid)})
            CFRelease(ref);
        for (int i = 0; i < 200 && !listed(); ++i) usleep(10000);
    }
    ~FakeDevice() {
        if (device_ != kAudioObjectUnknown) AudioHardwareDestroyAggregateDevice(device_);
    }
    FakeDevice(const FakeDevice&) = delete;
    FakeDevice& operator=(const FakeDevice&) = delete;

    bool listed() const {
        const auto devices = listCoreAudioDevices();
        return std::any_of(devices.begin(), devices.end(), [&](const DeviceEntry& d) { return d.id == uid_; });
    }
    const std::string& uid() const { return uid_; }

private:
    std::string uid_;
    AudioObjectID device_ = kAudioObjectUnknown;
};

class SilentSource final : public IRenderSource {
public:
    size_t render(uint8_t*, size_t) noexcept override { return 0; }
};

CoreAudioSettings settingsFor(const std::string& uid, bool shared = false) {
    CoreAudioSettings s;
    s.deviceId = uid;
    s.shared = shared;
    return s;
}

} // namespace

TEST(DeviceTime, CountsOnlyRequestsThatDoNotFollowTheOneBefore) {
    DeviceTime time;
    time.tookAsItsTimeRunsOn(1000, 512, 44100);
    time.tookAsItsTimeRunsOn(1512, 512, 44100);
    EXPECT_EQ(time.gaps(), 0u);
    time.tookAsItsTimeRunsOn(2024 + 441, 512, 44100);
    time.tookAsItsTimeRunsOn(2024 + 441 + 512, 512, 44100);
    EXPECT_EQ(time.gaps(), 1u);
    EXPECT_NEAR(time.longestGapMs(), 10.0, 0.001);
    time.restart();
    time.tookAsItsTimeRunsOn(0, 512, 44100);
    EXPECT_EQ(time.gaps(), 1u);
    time.reset();
    EXPECT_EQ(time.gaps(), 0u);
    EXPECT_EQ(time.longestGapMs(), 0.0);
}

TEST(DeviceTime, AStreamBeginsOnceARequestFollowsTheOneBefore) {
    DeviceTime time;
    EXPECT_FALSE(time.tookAsItsTimeRunsOn(1000, 512, 44100));
    EXPECT_TRUE(time.tookAsItsTimeRunsOn(1512, 512, 44100));
    EXPECT_TRUE(time.tookAsItsTimeRunsOn(4000, 512, 44100));
    EXPECT_EQ(time.gaps(), 1u);

    time.reset();
    EXPECT_FALSE(time.tookAsItsTimeRunsOn(1000, 512, 44100));
    EXPECT_FALSE(time.tookAsItsTimeRunsOn(1512 + 1796, 512, 44100));
    EXPECT_EQ(time.gaps(), 0u);
    EXPECT_TRUE(time.tookAsItsTimeRunsOn(2024 + 1796, 512, 44100));
}

TEST(DeviceTime, ADeviceWhoseTimeNeverRunsOnStillPlays) {
    DeviceTime time;
    for (uint32_t request = 0; request < DeviceTime::kSettlesWithin; ++request)
        EXPECT_FALSE(time.tookAsItsTimeRunsOn(request * 5000.0, 512, 44100)) << request;
    EXPECT_TRUE(time.tookAsItsTimeRunsOn(1e6, 512, 44100));
}

TEST(CoreAudioOutput, ListsEveryOutputByItsUidWithTheDefault) {
    const auto devices = listCoreAudioDevices();
    const std::string fallback = defaultCoreAudioDevice();
    if (devices.empty()) GTEST_SKIP() << "this Mac has no output device";
    for (const auto& d : devices) {
        EXPECT_FALSE(d.id.empty());
        EXPECT_FALSE(d.name.empty());
        EXPECT_EQ(d.container, d.id);
    }
    EXPECT_TRUE(std::any_of(devices.begin(), devices.end(), [&](const DeviceEntry& d) { return d.id == fallback; }));
}

TEST(CoreAudioOutput, AMissingDeviceIsNotReplaced) {
    auto output = createCoreAudioOutput(settingsFor("no such device"));
    SilentSource source;
    try {
        output->open({44100, 2, SampleType::Float32}, &source);
        FAIL();
    } catch (const Error& e) {
        EXPECT_EQ(e.code(), ErrorCode::DeviceNotFound);
    }
}

TEST(CoreAudioOutput, AFakeDeviceIsListedWatchedAndPlayedSharedOnly) {
    std::atomic<bool> appeared = false;
    const auto watcher = watchAudioDevices([&] { appeared = true; });
    FakeDevice fake;
    if (!fake.listed()) GTEST_SKIP() << "CoreAudio made no aggregate device";
    for (int i = 0; i < 200 && !appeared; ++i) usleep(10000);
    EXPECT_TRUE(appeared);

    SilentSource source;
    auto shared = createCoreAudioOutput(settingsFor(fake.uid(), true));
    DeviceFormat format{0, 2, SampleType::Float32};
    for (uint32_t rate : {44100u, 48000u, 88200u, 96000u})
        if (shared->supports({rate, 2, SampleType::Float32})) format.sampleRate = rate;
    ASSERT_NE(format.sampleRate, 0u);
    EXPECT_FALSE(shared->supports({format.sampleRate, 2, SampleType::Int24In32}));
    EXPECT_FALSE(shared->supports({format.sampleRate, 2, SampleType::Dsd8}));

    auto exclusive = createCoreAudioOutput(settingsFor(fake.uid()));
    EXPECT_FALSE(exclusive->supports(format));
    try {
        exclusive->open(format, &source);
        FAIL() << "opened without hog mode";
    } catch (const Error& e) {
        EXPECT_EQ(e.code(), ErrorCode::DeviceInUse);
    }

    shared->open(format, &source);
    EXPECT_EQ(shared->status().mode, "CoreAudio shared");
    EXPECT_TRUE(shared->status().detail.starts_with("physical ")) << shared->status().detail;
    shared->close();
}

#endif
