// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <windows.h>

#include <array>
#include <atomic>
#include <chrono>
#include <future>
#include <optional>
#include <set>
#include <string>
#include <thread>

#include <wil/resource.h>

#include "OutputBridge/AsioCallbacks.h"
#include "OutputBridge/AsioDriverLoader.h"

using namespace camel::audio;
using namespace std::chrono_literals;

namespace {

struct Target final : asio::CallbackTarget {
    long switched = -1, selector = 0;
    int rateChanges = 0;
    void onBufferSwitch(long index) noexcept override { switched = index; }
    void onRateChanged() noexcept override { ++rateChanges; }
    long onMessage(long s, long) noexcept override {
        selector = s;
        return 7;
    }
};

struct Silence final : IRenderSource {
    size_t render(uint8_t*, size_t) noexcept override { return 0; }
};

struct DriverAtAnotherRate final : asio::Driver {
    explicit DriverAtAnotherRate(double runsAt) : runsAt_(runsAt) {}
    virtual ~DriverAtAnotherRate() = default;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        delete this;
        return 0;
    }

    asio::Bool init(void*) override { return asio::kTrue; }
    void getDriverName(char* name) override { strcpy_s(name, 32, "Another rate"); }
    long getDriverVersion() override { return 1; }
    void getErrorMessage(char* text) override { text[0] = 0; }
    asio::Status start() override {
        playing_ = std::jthread([this](const std::stop_token& stop) {
            const wil::unique_handle timer(
                CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS));
            const auto began = std::chrono::steady_clock::now();
            for (uint64_t call = 0; !stop.stop_requested(); ++call) {
                const std::chrono::duration<double> due(double(call) * kFrames / runsAt_);
                const std::chrono::duration<double> early = due - (std::chrono::steady_clock::now() - began);
                if (early > 100us) {
                    LARGE_INTEGER wait{};
                    wait.QuadPart = -int64_t(early.count() * 1e7);
                    SetWaitableTimer(timer.get(), &wait, 0, nullptr, nullptr, FALSE);
                    WaitForSingleObject(timer.get(), INFINITE);
                }
                callbacks_->bufferSwitch(long(call % 2), asio::kTrue);
            }
        });
        return asio::kOk;
    }
    asio::Status stop() override {
        playing_ = {};
        return asio::kOk;
    }
    asio::Status getChannels(long* inputs, long* outputs) override {
        *inputs = 0;
        *outputs = 2;
        return asio::kOk;
    }
    asio::Status getLatencies(long* input, long* output) override {
        *input = *output = kFrames;
        return asio::kOk;
    }
    asio::Status getBufferSize(long* minimum, long* maximum, long* preferred, long* granularity) override {
        *minimum = *maximum = *preferred = kFrames;
        *granularity = 0;
        return asio::kOk;
    }
    asio::Status canSampleRate(asio::SampleRate) override { return asio::kOk; }
    asio::Status getSampleRate(asio::SampleRate* rate) override {
        *rate = set_;
        return asio::kOk;
    }
    asio::Status setSampleRate(asio::SampleRate rate) override {
        set_ = rate;
        return asio::kOk;
    }
    asio::Status getClockSources(void*, long*) override { return asio::kOk; }
    asio::Status setClockSource(long) override { return asio::kOk; }
    asio::Status getSamplePosition(asio::Samples*, asio::Samples*) override { return asio::kOk; }
    asio::Status getChannelInfo(asio::ChannelInfo* info) override {
        info->type = asio::sample::kInt32Lsb;
        return asio::kOk;
    }
    asio::Status createBuffers(asio::BufferInfo* infos, long count, long, asio::Callbacks* callbacks) override {
        callbacks_ = callbacks;
        for (long channel = 0; channel < count; ++channel)
            for (size_t half = 0; half < 2; ++half) infos[channel].buffers[half] = buffers_[size_t(channel)][half].data();
        return asio::kOk;
    }
    asio::Status disposeBuffers() override { return asio::kOk; }
    asio::Status controlPanel() override { return asio::kOk; }
    asio::Status future(long, void*) override { return -1; }
    asio::Status outputReady() override { return -1; }

private:
    static constexpr long kFrames = 4096;
    double runsAt_;
    asio::SampleRate set_ = 44100;
    asio::Callbacks* callbacks_ = nullptr;
    std::array<std::array<std::array<int32_t, kFrames>, 2>, 2> buffers_{};
    std::jthread playing_;
};

std::optional<std::string> askedWhenOpenedAt768000(double runsAt, std::chrono::seconds wait) {
    Silence silence;
    std::promise<std::string> asked;
    std::atomic<bool> first{true};
    const auto answer = [&](const std::string& what) {
        if (first.exchange(false)) asked.set_value(what);
    };
    const auto output = createAsioOutput({}, [&](const std::string&) { return new DriverAtAnotherRate(runsAt); });
    output->setRestartHandler([&] { answer("restart"); });
    output->setErrorHandler([&](const Error& e) { answer(e.what()); });
    output->open({768000, 2, SampleType::Int32}, &silence);
    output->start();
    auto said = asked.get_future();
    const bool spoke = said.wait_for(wait) == std::future_status::ready;
    output->close();
    return spoke ? std::optional(said.get()) : std::nullopt;
}

} // namespace

TEST(AsioOutput, ADriverThatRunsAtAnotherRateThanItSaysIsOpenedAgainAndThenGivenUp) {
    EXPECT_EQ(askedWhenOpenedAt768000(768000, 2s), std::nullopt);
    EXPECT_EQ(askedWhenOpenedAt768000(705600, 20s), "restart");
    EXPECT_EQ(askedWhenOpenedAt768000(705600, 20s), "restart");
    EXPECT_EQ(askedWhenOpenedAt768000(705600, 20s), "the ASIO driver runs at 705.6 kHz though it was set to 768 kHz");
    EXPECT_EQ(askedWhenOpenedAt768000(705600, 20s), "restart");
    EXPECT_EQ(askedWhenOpenedAt768000(768000, 2s), std::nullopt);
}

// Two drivers at once (docs/Plan.md §5.12): each output's callbacks reach it alone, as one shared target once sent every
// driver's callbacks to the output opened last.
TEST(AsioCallbacks, EachBoundOutputsCallbacksReachItAlone) {
    std::array<Target, asio::kCallbackSlots> targets;
    std::array<asio::Callbacks*, asio::kCallbackSlots> callbacks{};
    std::set<asio::Callbacks*> distinct;
    for (size_t i = 0; i < targets.size(); ++i) {
        callbacks[i] = asio::bindCallbacks(&targets[i]);
        ASSERT_NE(callbacks[i], nullptr) << i;
        distinct.insert(callbacks[i]);
    }
    EXPECT_EQ(distinct.size(), targets.size());
    for (size_t i = 0; i < targets.size(); ++i) {
        callbacks[i]->bufferSwitch(long(i), asio::kTrue);
        EXPECT_EQ(callbacks[i]->bufferSwitchTimeInfo(nullptr, long(i) + 10, asio::kTrue), nullptr);
        callbacks[i]->sampleRateChanged(48000);
        EXPECT_EQ(callbacks[i]->message(long(i) + 100, 0, nullptr, nullptr), 7);
    }
    for (size_t i = 0; i < targets.size(); ++i) {
        EXPECT_EQ(targets[i].switched, long(i) + 10) << i;
        EXPECT_EQ(targets[i].rateChanges, 1) << i;
        EXPECT_EQ(targets[i].selector, long(i) + 100) << i;
    }
    for (auto& target : targets) asio::releaseCallbacks(&target);
}

TEST(AsioCallbacks, AFullSetRefusesAnotherAndAReleasedSlotIsTakenAgain) {
    std::array<Target, asio::kCallbackSlots> targets;
    std::array<asio::Callbacks*, asio::kCallbackSlots> callbacks{};
    for (size_t i = 0; i < targets.size(); ++i) callbacks[i] = asio::bindCallbacks(&targets[i]);
    Target more;
    EXPECT_EQ(asio::bindCallbacks(&more), nullptr);
    asio::releaseCallbacks(&targets[1]);
    callbacks[1]->bufferSwitch(5, asio::kTrue); // reaches nothing once released
    EXPECT_EQ(targets[1].switched, -1);
    EXPECT_EQ(callbacks[1]->message(1, 0, nullptr, nullptr), 0);
    EXPECT_EQ(asio::bindCallbacks(&more), callbacks[1]);
    callbacks[1]->bufferSwitch(3, asio::kTrue);
    EXPECT_EQ(more.switched, 3);
    asio::releaseCallbacks(&more);
    for (auto& target : targets) asio::releaseCallbacks(&target);
}
