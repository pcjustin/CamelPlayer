// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <windows.h>

#include <dbghelp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "Engine/PlaybackEngine.h"
#include "TestUtil.h"

using namespace camel;
using namespace camel::audio;
using namespace std::chrono_literals;

namespace {
struct Route {
    Backend backend;
    const char* device;
};

const Route routes[] = {{Backend::Wasapi, "Chord"},
                        {Backend::Asio, "Chord"},
                        {Backend::Ks, "Chord"},
                        {Backend::Wasapi, "Cirrus"},
                        {Backend::Ks, "Cirrus"}};

bool selectDevice(Settings& settings, Backend backend, const char* name) {
    const auto devices = backend == Backend::Wasapi ? listWasapiDevices()
                         : backend == Backend::Asio ? listAsioDrivers()
                                                    : listKsPins();
    const auto it = std::find_if(devices.begin(), devices.end(), [&](const DeviceEntry& device) {
        return device.name.find(name) != std::string::npos && device.name.find("unavailable") == std::string::npos;
    });
    if (it == devices.end()) return false;
    settings.backend = backend;
    if (backend == Backend::Wasapi)
        settings.wasapi.deviceId = it->id;
    else if (backend == Backend::Asio)
        settings.asio.driverClsid = it->id;
    else
        settings.ks.deviceId = it->id;
    return true;
}

// When playback does not advance, a 3 s timeline shows whether it starts late or stays stuck.
std::string stallTrace(PlaybackEngine& engine) {
    std::string trace;
    for (int i = 0; i < 30; i++) {
        std::this_thread::sleep_for(100ms);
        const auto s = engine.snapshot();
        trace += " " + std::to_string(s.position) + (s.error ? "!" : "") + "/u" + std::to_string(s.underruns);
    }
    const auto s = engine.snapshot();
    return "positions every 100 ms:" + trace + "; " + s.outputStatus.mode + ", " + s.outputStatus.detail + ", buffer " +
           std::to_string(s.outputStatus.bufferFrames) + (s.error ? ", error " + s.errorDetail : "");
}

void expectPlaying(PlaybackEngine& engine, Backend backend, const char* phase) {
    SCOPED_TRACE(phase);
    engine.waitIdle();
    auto snap = engine.snapshot();
    ASSERT_FALSE(snap.error) << snap.errorDetail;
    ASSERT_EQ(snap.state, PlayState::Playing);
    ASSERT_TRUE(snap.output);
    ASSERT_TRUE(snap.source);
    EXPECT_EQ(snap.backend, backend);
    EXPECT_EQ(snap.output->sampleRate, snap.source->sampleRate);
    EXPECT_TRUE(snap.bitPerfect());
    const auto position = snap.position;
    std::this_thread::sleep_for(350ms);
    snap = engine.snapshot();
    EXPECT_FALSE(snap.error) << snap.errorDetail;
    EXPECT_GT(snap.position, position) << stallTrace(engine);
    EXPECT_EQ(snap.underruns, 0u);
}

// Milliseconds until `done` holds, polled every millisecond; -1 after 5 s.
template <class Done> double msUntil(Done done) {
    const auto start = std::chrono::steady_clock::now();
    while (!done()) {
        if (std::chrono::steady_clock::now() - start > 5s) return -1;
        std::this_thread::sleep_for(1ms);
    }
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

double median(std::vector<double> times) {
    std::ranges::sort(times);
    return times[times.size() / 2];
}

std::string listed(const std::vector<double>& times) {
    std::string text;
    for (const double t : times) text += (text.empty() ? "" : ", ") + std::to_string(std::lround(t));
    return "median " + std::to_string(std::lround(median(times))) + " ms (" + text + ")";
}
} // namespace

class HardwarePlayback : public ::testing::TestWithParam<int> {};

std::string hardwareCaseName(const ::testing::TestParamInfo<HardwarePlayback::ParamType>& info) {
    const auto& route = routes[info.param];
    return std::string(route.device) + "_" + backendId(route.backend);
}

// Opt in with --gtest_also_run_disabled_tests --gtest_filter=M0_21/*.
TEST_P(HardwarePlayback, DISABLED_PlayPauseSeekStopAndSwitch) {
    const auto route = routes[GetParam()];
    Settings settings;
    ASSERT_TRUE(selectDevice(settings, route.backend, route.device));
    const auto file = testutil::tempDir().parent_path().parent_path() / "testdata" / "Sample_BeeMoved_96kHz24bit.flac";
    ASSERT_TRUE(std::filesystem::exists(file));
    RecordProperty("device", route.device);
    RecordProperty("backend", backendName(route.backend));
    PlaybackEngine engine(settings);
    engine.openAndPlay(file);
    ASSERT_NO_FATAL_FAILURE(expectPlaying(engine, settings.backend, "start"));
    engine.pause();
    engine.waitIdle();
    ASSERT_EQ(engine.snapshot().state, PlayState::Paused);
    std::this_thread::sleep_for(150ms);
    const auto pausedPosition = engine.snapshot().position;
    std::this_thread::sleep_for(150ms);
    EXPECT_EQ(engine.snapshot().position, pausedPosition);
    engine.play();
    ASSERT_NO_FATAL_FAILURE(expectPlaying(engine, settings.backend, "resume"));
    const uint64_t target = 10ull * engine.snapshot().source->sampleRate;
    engine.seek(target);
    engine.waitIdle();
    ASSERT_NO_FATAL_FAILURE(expectPlaying(engine, settings.backend, "seek"));
    EXPECT_GE(engine.snapshot().position, target);
    EXPECT_LT(engine.snapshot().position, target + 2ull * engine.snapshot().source->sampleRate);
    for (const auto nextRoute : routes) {
        if (std::string(nextRoute.device) != route.device || nextRoute.backend == route.backend) continue;
        ASSERT_TRUE(selectDevice(settings, nextRoute.backend, route.device));
        const auto before = engine.snapshot().position;
        engine.applySettings(settings);
        ASSERT_NO_FATAL_FAILURE(expectPlaying(engine, settings.backend, "backend switch"));
        EXPECT_GE(engine.snapshot().position, before);
    }
    engine.stop();
    engine.waitIdle();
    EXPECT_EQ(engine.snapshot().state, PlayState::Stopped);
    EXPECT_EQ(engine.snapshot().position, 0u);
    EXPECT_FALSE(engine.snapshot().output);
    engine.play();
    ASSERT_NO_FATAL_FAILURE(expectPlaying(engine, settings.backend, "replay"));
    engine.stop();
    engine.waitIdle();
}

namespace {
// From the request until the new position is heard, the next track is heard, or the engine is paused, on the Chord over
// ASIO, for two files in one format of 30 s each. Played from CAMEL_ASIO_RESPONSE_DIR (a share, say) when it is set,
// where the times are only reported, as they are the network's too.
void measureResponse(std::filesystem::path first, std::filesystem::path second, uint32_t rate) {
    Settings settings;
    ASSERT_TRUE(selectDevice(settings, Backend::Asio, "Chord"));
    wchar_t dir[MAX_PATH];
    const DWORD length = GetEnvironmentVariableW(L"CAMEL_ASIO_RESPONSE_DIR", dir, DWORD(std::size(dir)));
    const bool local = !length || length >= std::size(dir);
    if (!local) {
        for (auto* file : {&first, &second}) {
            const auto copy = std::filesystem::path(dir) / file->filename();
            std::filesystem::copy_file(*file, copy, std::filesystem::copy_options::overwrite_existing);
            *file = copy;
        }
    }
    PlaybackEngine engine(settings);
    std::vector<double> seeks, changes, pauses, plays;
    for (int round = 0; round < 5; ++round) {
        const auto& file = round % 2 ? second : first;
        engine.openAndPlay(file);
        ASSERT_TRUE(engine.waitForState(PlayState::Playing, 5s)) << engine.snapshot().errorDetail;
        std::this_thread::sleep_for(1s);

        const uint64_t target = uint64_t(10 + round) * rate;
        engine.seek(target);
        seeks.push_back(msUntil([&] {
            const auto s = engine.snapshot();
            return s.state == PlayState::Playing && s.position > target;
        }));
        std::this_thread::sleep_for(1s);

        const auto& next = round % 2 ? first : second;
        engine.openAndPlay(next);
        changes.push_back(msUntil([&] {
            const auto s = engine.snapshot();
            return s.file == next && s.state == PlayState::Playing && s.position > 0 && s.position < 5ull * rate;
        }));
        std::this_thread::sleep_for(1s);

        engine.pause();
        pauses.push_back(msUntil([&] { return engine.snapshot().state == PlayState::Paused; }));
        std::this_thread::sleep_for(100ms);
        const uint64_t paused = engine.snapshot().position;
        std::this_thread::sleep_for(200ms);
        EXPECT_EQ(engine.snapshot().position, paused);
        engine.play();
        plays.push_back(msUntil([&] {
            const auto s = engine.snapshot();
            return s.state == PlayState::Playing && s.position > paused;
        }));
        std::this_thread::sleep_for(500ms);
        EXPECT_FALSE(engine.snapshot().error) << engine.snapshot().errorDetail;
        EXPECT_EQ(engine.snapshot().underruns, 0u);
    }
    const auto status = engine.snapshot().outputStatus;
    // Paused for longer, the device has stopped, and starts again at play.
    engine.pause();
    std::this_thread::sleep_for(3s);
    const uint64_t paused = engine.snapshot().position;
    engine.play();
    const double resumed = msUntil([&] {
        const auto s = engine.snapshot();
        return s.state == PlayState::Playing && s.position > paused;
    });
    EXPECT_GE(resumed, 0);
    EXPECT_LT(resumed, 500);
    engine.stop();
    engine.waitIdle();
    std::printf("%s, %s, buffer %u frames (%.1f ms)\n", status.mode.c_str(), status.detail.c_str(), status.bufferFrames,
                status.periodMs);
    std::printf("seek: %s\nchange: %s\npause: %s\nplay: %s\n", listed(seeks).c_str(), listed(changes).c_str(),
                listed(pauses).c_str(), listed(plays).c_str());
    if (!local) return;
    EXPECT_LT(median(seeks), 120);
    EXPECT_LT(median(changes), 120);
    EXPECT_LT(median(pauses), 50);
    EXPECT_LT(median(plays), 50);
}
} // namespace

// Opt in with --gtest_also_run_disabled_tests --gtest_filter=AsioResponseHardware.*. A -40 dB tone.
TEST(AsioResponseHardware, DISABLED_SeekChangeAndPauseOnTheChord) {
    constexpr uint32_t kRate = 44100;
    measureResponse(testutil::generatedFile({"asio-response-a", kRate, 16, 2, 30.0, true, -40.0}),
                    testutil::generatedFile({"asio-response-b", kRate, 16, 2, 30.0, true, -40.0}), kRate);
}

// A file read at over 1 MB/s, which a share measures before it plays: a -40 dB tone over noise in its 14 lowest bits
// (about -60 dB), so it does not compress.
TEST(AsioResponseHardware, DISABLED_SeekChangeAndPauseOnTheChordInHighResolution) {
    constexpr uint32_t kRate = 352800;
    std::vector<std::filesystem::path> files;
    for (const char* name : {"asio-response-hires-a.flac", "asio-response-hires-b.flac"}) {
        const auto path = testutil::tempDir() / name;
        if (!std::filesystem::exists(path)) {
            uint32_t noise = 7; // the same noise every time, from a linear congruential generator
            std::vector<int32_t> samples(size_t(kRate) * 30 * 2);
            for (size_t i = 0; i < samples.size(); ++i) {
                const size_t frame = i / 2;
                const double tone = 0.01 * std::sin(2 * std::numbers::pi * 440.0 * double(frame) / kRate);
                noise = noise * 1664525u + 1013904223u;
                samples[i] = int32_t(std::lround(tone * 8388607.0)) + int32_t((noise >> 8) & 0x3fff) - 0x2000;
            }
            camel::audio::testaudio::writeFlacSamples(path, samples, kRate, 24, 2);
        }
        files.push_back(path);
    }
    measureResponse(files[0], files[1], kRate);
}

INSTANTIATE_TEST_SUITE_P(M0_21, HardwarePlayback, ::testing::Values(0, 1, 2, 3, 4), hardwareCaseName);

namespace {

class SilenceHeldOnce final : public IRenderSource {
public:
    std::atomic<int64_t> holdMs{0};
    std::atomic<uint64_t> taken{0};

    size_t render(uint8_t*, size_t frames) noexcept override {
        if (const int64_t held = holdMs.exchange(0)) std::this_thread::sleep_for(std::chrono::milliseconds(held));
        taken += frames;
        return 0;
    }
};

struct HeldRoute {
    const char* name;
    const char* device;
    Backend backend;
    void (*choose)(Settings&);
};

void polled(Settings& s) {
    s.wasapi.eventDriven = false;
}
void shared(Settings& s) {
    s.wasapi.shared = true;
}
void sharedPolled(Settings& s) {
    shared(s);
    polled(s);
}

const std::array heldRoutes{
    HeldRoute{"CirrusExclusiveEvent", "Cirrus", Backend::Wasapi, [](Settings&) {}},
    HeldRoute{"CirrusExclusivePolling", "Cirrus", Backend::Wasapi, polled},
    HeldRoute{"CirrusSharedEvent", "Cirrus", Backend::Wasapi, shared},
    HeldRoute{"CirrusSharedPolling", "Cirrus", Backend::Wasapi, sharedPolled},
    HeldRoute{"CirrusWaveRtEvent", "Cirrus", Backend::Ks, [](Settings& s) { s.ks.mode = KsMode::WaveRtEvent; }},
    HeldRoute{"CirrusWaveRtPolling", "Cirrus", Backend::Ks, [](Settings& s) { s.ks.mode = KsMode::WaveRtPoll; }},
    HeldRoute{"ChordExclusiveEvent", "Chord", Backend::Wasapi, [](Settings&) {}},
    HeldRoute{"ChordExclusivePolling", "Chord", Backend::Wasapi, polled},
    HeldRoute{"ChordSharedEvent", "Chord", Backend::Wasapi, shared},
    HeldRoute{"ChordSharedPolling", "Chord", Backend::Wasapi, sharedPolled},
    HeldRoute{"ChordStandard", "Chord", Backend::Ks, [](Settings& s) { s.ks.mode = KsMode::Standard; }},
};

std::optional<DeviceFormat> takenBy(IOutput& output) {
    for (const uint32_t rate : {44100U, 48000U})
        for (const SampleType type : {SampleType::Int16, SampleType::Int32, SampleType::Float32})
            if (const DeviceFormat format{.sampleRate = rate, .channels = 2, .type = type}; output.supports(format))
                return format;
    return std::nullopt;
}

} // namespace

class HeldOutputHardware : public ::testing::TestWithParam<HeldRoute> {};

TEST_P(HeldOutputHardware, DISABLED_CountsTheTimeTheDeviceHadNothing) {
    Settings settings;
    if (!selectDevice(settings, GetParam().backend, GetParam().device)) GTEST_SKIP() << GetParam().device << " is not connected";
    GetParam().choose(settings);
    SilenceHeldOnce source;
    const auto output = createOutput(settings);
    const auto format = takenBy(*output);
    ASSERT_TRUE(format);
    output->open(*format, &source);
    output->start();
    std::this_thread::sleep_for(1500ms);
    const auto steady = output->status();
    EXPECT_EQ(steady.lateCallbacks, 0U) << steady.mode << ", " << steady.detail;

    source.holdMs = int64_t(150 + steady.bufferFrames * 1000.0 / format->sampleRate);
    std::this_thread::sleep_for(4500ms);
    const auto held = output->status();
    EXPECT_EQ(held.lateCallbacks, 1U) << held.mode << ", " << held.detail;
    EXPECT_GE(held.longestGapMs, 50) << "a driver may hold some of its own";
    EXPECT_LE(held.longestGapMs, 190);
    RecordProperty("longestGapMs", std::to_string(held.longestGapMs));

    output->pause();
    std::this_thread::sleep_for(500ms);
    output->start();
    std::this_thread::sleep_for(2500ms);
    EXPECT_EQ(output->status().lateCallbacks, 1U) << "a pause is no gap";
    output->close();
}

INSTANTIATE_TEST_SUITE_P(Routes, HeldOutputHardware, ::testing::ValuesIn(heldRoutes),
                         [](const ::testing::TestParamInfo<HeldRoute>& route) { return std::string(route.param.name); });

TEST(StalledOutputHardware, DISABLED_ThePolledChordPlaysOnAtItsPace) {
    Settings settings;
    if (!selectDevice(settings, Backend::Wasapi, "Chord")) GTEST_SKIP() << "the Chord is not connected";
    polled(settings);
    SilenceHeldOnce source;
    const auto output = createOutput(settings);
    const auto format = takenBy(*output);
    ASSERT_TRUE(format);
    output->open(*format, &source);
    output->start();
    std::this_thread::sleep_for(8s);
    source.holdMs = int64_t(150 + output->status().bufferFrames * 1000.0 / format->sampleRate);
    std::this_thread::sleep_for(2500ms);

    const auto from = std::chrono::steady_clock::now();
    const uint64_t takenBefore = source.taken;
    std::this_thread::sleep_for(3s);
    const double passedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
    const double playedMs = double(source.taken - takenBefore) * 1000.0 / format->sampleRate;
    RecordProperty("lostMs", std::to_string(passedMs - playedMs));
    EXPECT_NEAR(playedMs, passedMs, 50) << output->status().detail;
    output->close();
}

namespace {

struct Entry {
    const wchar_t* module;
    const char* function;
};

struct Watched {
    const char* name;
    std::array<Entry, 4> entries;
};

const std::array watchedCalls{
    Watched{"memory",
            {Entry{L"ntdll.dll", "RtlAllocateHeap"}, Entry{L"ntdll.dll", "RtlReAllocateHeap"}, Entry{L"ntdll.dll", "RtlFreeHeap"},
             Entry{L"ntdll.dll", "NtAllocateVirtualMemory"}}},
    Watched{"locks",
            {Entry{L"msvcp140.dll", "_Mtx_lock"}, Entry{L"ntdll.dll", "RtlEnterCriticalSection"},
             Entry{L"ntdll.dll", "RtlAcquireSRWLockShared"}, Entry{L"ntdll.dll", "NtWaitForAlertByThreadId"}}},
    Watched{"files and sleeps",
            {Entry{L"ntdll.dll", "NtReadFile"}, Entry{L"ntdll.dll", "NtCreateFile"}, Entry{L"ntdll.dll", "NtOpenFile"},
             Entry{L"ntdll.dll", "NtDelayExecution"}}},
};

struct Hit {
    size_t which = 0;
    bool rendering = false, commanded = false;
    size_t depth = 0;
    std::array<DWORD64, 16> stack{};
};

class ThreadWatch {
public:
    explicit ThreadWatch(const Watched& calls) : calls_(calls) {
        hits_ = 0;
        for (size_t i = 0; i < at_.size(); ++i) {
            const auto module = GetModuleHandleW(calls.entries[i].module);
            at_[i] = module ? reinterpret_cast<DWORD64>(GetProcAddress(module, calls.entries[i].function)) : 0;
        }
        static const bool handled = AddVectoredExceptionHandler(1, &onException) != nullptr;
        exclusiveLock_ = importOf("AcquireSRWLockExclusive");
        if (exclusiveLock_) replaceImport(&lockExclusive);
        ready_ = handled && exclusiveLock_ && std::ranges::all_of(at_, [](DWORD64 address) { return address != 0; });
        on_ = ready_;
    }
    ~ThreadWatch() { stop(); }
    ThreadWatch(const ThreadWatch&) = delete;
    ThreadWatch& operator=(const ThreadWatch&) = delete;

    bool ready() const { return ready_; }

    static void follow() {
        if (!on_ || thread_ == GetCurrentThreadId()) return;
        thread_ = GetCurrentThreadId();
        ++followed;
        RaiseException(kArm, 0, 0, nullptr);
    }

    static void leave() {
        if (const DWORD thread = thread_.exchange(0)) clearBreakpoints(thread);
    }

    void stop() {
        on_ = false;
        leave();
        if (exclusiveLock_) replaceImport(exclusiveLockWas_);
        exclusiveLock_ = nullptr;
    }

    struct Calls {
        std::map<std::string, size_t> ours, others;
    };

    Calls calls() const {
        Calls found;
        for (size_t i = 0; i < std::min<size_t>(hits_, record_.size()); ++i) {
            const auto& hit = record_[i];
            std::string text = hit.which < 4 ? calls_.entries[hit.which].function : "AcquireSRWLockExclusive";
            text += hit.rendering ? " in render" : hit.commanded ? " at a start or a pause" : " while playing";
            for (size_t frame = 0; frame < hit.depth; ++frame) text += "\n      " + nameOf(hit.stack[frame]);
            const bool ours = hit.rendering || (!hit.commanded && callerIsThisProgram(hit));
            ++(ours ? found.ours : found.others)[text];
        }
        if (hits_ > record_.size()) found.ours["more calls than there is room for"] = hits_ - record_.size();
        return found;
    }

    static inline std::atomic<bool> rendering{false}, commanded{false};
    static inline std::atomic<size_t> followed{0};

private:
    static void note(size_t which, CONTEXT context) noexcept {
        const size_t at = hits_.fetch_add(1);
        if (at >= record_.size()) return;
        auto& hit = record_[at];
        hit.which = which;
        hit.rendering = rendering;
        hit.commanded = commanded;
        hit.depth = 0;
        while (hit.depth < hit.stack.size() && context.Rip) {
            hit.stack[hit.depth++] = context.Rip;
            DWORD64 base = 0, frame = 0;
            void* handlerData = nullptr;
            if (const auto function = RtlLookupFunctionEntry(context.Rip, &base, nullptr)) {
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, context.Rip, function, &context, &handlerData, &frame, nullptr);
            } else {
                context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
                context.Rsp += sizeof(DWORD64);
            }
        }
    }

    static LONG CALLBACK onException(EXCEPTION_POINTERS* exception) {
        auto& context = *exception->ContextRecord;
        if (exception->ExceptionRecord->ExceptionCode == kArm) {
            setBreakpoints(context, at_);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (exception->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !(context.Dr6 & 0xf))
            return EXCEPTION_CONTINUE_SEARCH;
        const auto which = size_t(std::countr_zero(unsigned(context.Dr6 & 0xf)));
        if (GetCurrentThreadId() != thread_) {
            setBreakpoints(context, {});
        } else if (!noting_.exchange(true)) {
            note(which, context);
            noting_ = false;
        }
        context.Dr6 = 0;
        constexpr DWORD kResumePastBreakpoint = 1u << 16;
        context.EFlags |= kResumePastBreakpoint;
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    static void WINAPI lockExclusive(SRWLOCK* lock) {
        if (GetCurrentThreadId() == thread_ && !noting_.exchange(true)) {
            CONTEXT here;
            RtlCaptureContext(&here);
            note(4, here);
            noting_ = false;
        }
        exclusiveLockWas_(lock);
    }

    using LockExclusive = void(WINAPI*)(SRWLOCK*);

    static LockExclusive* importOf(const char* function) {
        const auto base = reinterpret_cast<std::byte*>(GetModuleHandleW(nullptr));
        ULONG size = 0;
        const auto* import = static_cast<const IMAGE_IMPORT_DESCRIPTOR*>(
            ImageDirectoryEntryToData(base, TRUE, IMAGE_DIRECTORY_ENTRY_IMPORT, &size));
        for (; import && import->Name; ++import) {
            const auto* name = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + import->OriginalFirstThunk);
            auto* slot = reinterpret_cast<IMAGE_THUNK_DATA*>(base + import->FirstThunk);
            for (; name->u1.AddressOfData; ++name, ++slot) {
                if (IMAGE_SNAP_BY_ORDINAL(name->u1.Ordinal)) continue;
                const auto* imported = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + name->u1.AddressOfData);
                if (std::string_view(imported->Name) == function) return reinterpret_cast<LockExclusive*>(&slot->u1.Function);
            }
        }
        return nullptr;
    }

    void replaceImport(LockExclusive with) {
        DWORD was = 0;
        VirtualProtect(static_cast<void*>(exclusiveLock_), sizeof *exclusiveLock_, PAGE_READWRITE, &was);
        const auto before = std::exchange(*exclusiveLock_, with);
        if (with == &lockExclusive) exclusiveLockWas_ = before;
        VirtualProtect(static_cast<void*>(exclusiveLock_), sizeof *exclusiveLock_, was, &was);
    }

    static void setBreakpoints(CONTEXT& context, const std::array<DWORD64, 4>& at) {
        context.ContextFlags |= CONTEXT_DEBUG_REGISTERS;
        context.Dr0 = at[0];
        context.Dr1 = at[1];
        context.Dr2 = at[2];
        context.Dr3 = at[3];
        context.Dr6 = 0;
        constexpr DWORD64 kAllFourOnExecution = 0b0101'0101;
        context.Dr7 = at[0] ? kAllFourOnExecution : 0;
    }

    static void clearBreakpoints(DWORD id) {
        const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, id);
        if (!thread) return;
        if (SuspendThread(thread) != DWORD(-1)) {
            CONTEXT context{};
            context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(thread, &context)) {
                setBreakpoints(context, {});
                SetThreadContext(thread, &context);
            }
            ResumeThread(thread);
        }
        CloseHandle(thread);
    }

    static HMODULE moduleOf(DWORD64 address) {
        HMODULE module = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<const wchar_t*>(address), &module);
        return module;
    }

    static bool callerIsThisProgram(const Hit& hit) {
        for (size_t frame = 0; frame < hit.depth; ++frame) {
            const HMODULE module = moduleOf(hit.stack[frame]);
            if (module == GetModuleHandleW(nullptr)) return true;
            const bool runtime = std::ranges::any_of(std::array{L"ntdll.dll", L"kernelbase.dll", L"kernel32.dll", L"ucrtbase.dll",
                                                                L"msvcp140.dll", L"vcruntime140.dll", L"vcruntime140_1.dll"},
                                                     [&](const wchar_t* name) { return module == GetModuleHandleW(name); });
            if (!runtime) return false;
        }
        return false;
    }

    static std::string nameOf(DWORD64 address) {
        [[maybe_unused]] static const bool loaded = [] {
            SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
            return SymInitialize(GetCurrentProcess(), nullptr, TRUE) != FALSE;
        }();
        std::array<wchar_t, MAX_PATH> path{};
        GetModuleFileNameW(moduleOf(address), path.data(), DWORD(path.size()));
        std::string name = std::filesystem::path(path.data()).filename().string();
        alignas(SYMBOL_INFO) std::array<char, sizeof(SYMBOL_INFO) + 512> buffer{};
        auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer.data());
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = 511;
        DWORD64 offset = 0;
        if (SymFromAddr(GetCurrentProcess(), address, &offset, symbol)) name += std::string("!") + symbol->Name;
        return name;
    }

    static inline std::array<Hit, 8192> record_{};
    static inline std::atomic<size_t> hits_{0};
    static inline std::atomic<DWORD> thread_{0};
    static inline std::atomic<bool> on_{false}, noting_{false};
    static inline std::array<DWORD64, 4> at_{};
    static constexpr DWORD kArm = 0xE0000390;
    static inline LockExclusive exclusiveLockWas_ = nullptr;

    const Watched& calls_;
    LockExclusive* exclusiveLock_ = nullptr;
    bool ready_ = false;
};

size_t callsOf(const std::map<std::string, size_t>& calls, const std::string& function) {
    size_t count = 0;
    for (const auto& [call, times] : calls)
        if (call.starts_with(function)) count += times;
    return count;
}

class WatchedOutput final : public IOutput, IRenderSource {
public:
    explicit WatchedOutput(const Settings& settings) : output_(createOutput(settings)) {
        output_->setErrorHandler([this](const Error& error) { raiseError(error); });
        output_->setRestartHandler([this] { raiseRestart(); });
    }

    bool supports(const DeviceFormat& format) override { return output_->supports(format); }
    void open(const DeviceFormat& format, IRenderSource* source) override {
        source_ = source;
        closing_ = false;
        output_->open(format, this);
    }
    void start() override {
        ThreadWatch::commanded = true;
        output_->start();
        ThreadWatch::commanded = false;
    }
    void pause() override {
        ThreadWatch::commanded = true;
        output_->pause();
        ThreadWatch::commanded = false;
    }
    void close() override {
        closing_ = true;
        ThreadWatch::leave();
        output_->close();
    }
    OutputStatus status() const override { return output_->status(); }
    bool gapless() const override { return output_->gapless(); }
    IOutput* device() override { return output_->device(); }

private:
    size_t render(uint8_t* to, size_t frames) noexcept override {
        if (!closing_) ThreadWatch::follow();
        ThreadWatch::rendering = true;
        const size_t rendered = source_->render(to, frames);
        ThreadWatch::rendering = false;
        return rendered;
    }
    bool writesSilence() const noexcept override { return source_->writesSilence(); }
    size_t boundaryInLastRender() const noexcept override { return source_->boundaryInLastRender(); }
    bool renderEnded() const noexcept override { return source_->renderEnded(); }
    bool renderedPoint(RenderedPoint& point) const noexcept override { return source_->renderedPoint(point); }
    StreamTrack streamTrack() const override { return source_->streamTrack(); }
    std::optional<StreamTrack> nextStreamTrack() const override { return source_->nextStreamTrack(); }

    std::unique_ptr<IOutput> output_;
    std::atomic<bool> closing_{false};
    IRenderSource* source_ = nullptr;
};

std::filesystem::path silentFile(const char* name, double seconds) {
    const auto path = testutil::tempDir() / name;
    constexpr uint32_t kRate = 44100;
    testaudio::writeFlacSamples(path, std::vector<int32_t>(size_t(kRate * seconds) * 2), kRate, 16, 2);
    return path;
}

} // namespace

TEST(DeviceThread, TheWatchSeesAnAllocationALockAFileReadAndASleep) {
    const auto file = testutil::testFile("24-96k");
    for (const auto& watched : watchedCalls) {
        ThreadWatch watch(watched);
        EXPECT_TRUE(watch.ready());
        std::thread([&] {
            static std::mutex mutex;
            static std::shared_mutex shared;
            ThreadWatch::follow();
            std::vector<char> bytes(size_t(GetTickCount64() % 7) + 4000);
            {
                const std::lock_guard lock(mutex);
            }
            {
                const std::lock_guard lock(shared);
            }
            {
                const std::shared_lock lock(shared);
            }
            std::ifstream(file, std::ios::binary).read(bytes.data(), 100);
            Sleep(1);
        }).join();
        watch.stop();
        const auto calls = watch.calls().ours;
        const std::string name = watched.name;
        if (name == "memory") {
            EXPECT_GE(callsOf(calls, "RtlAllocateHeap"), 1U);
            EXPECT_GE(callsOf(calls, "RtlFreeHeap"), 1U);
        } else if (name == "locks") {
            EXPECT_GE(callsOf(calls, "_Mtx_lock"), 1U);
            EXPECT_GE(callsOf(calls, "AcquireSRWLockExclusive"), 1U);
            EXPECT_GE(callsOf(calls, "RtlAcquireSRWLockShared"), 1U);
        } else {
            EXPECT_GE(callsOf(calls, "NtCreateFile"), 1U);
            EXPECT_GE(callsOf(calls, "NtReadFile"), 1U);
            EXPECT_GE(callsOf(calls, "NtDelayExecution"), 1U);
        }
    }
}

class DeviceThreadHardware : public ::testing::TestWithParam<HeldRoute> {};

TEST_P(DeviceThreadHardware, DISABLED_NeitherAllocatesLocksNorReads) {
    const auto& route = GetParam();
    Settings settings;
    if (!selectDevice(settings, route.backend, route.device)) GTEST_SKIP() << route.device << " is not connected";
    route.choose(settings);
    const auto first = silentFile("device-thread-a.flac", 3.0), second = silentFile("device-thread-b.flac", 1.5);
    for (const auto& watched : watchedCalls) {
        ThreadWatch watch(watched);
        ASSERT_TRUE(watch.ready());
        PlaybackEngine engine(settings, [](const Settings& s) { return std::make_unique<WatchedOutput>(s); });
        engine.openAndPlay(first);
        ASSERT_TRUE(engine.waitForState(PlayState::Playing, 5s)) << engine.snapshot().errorDetail;
        std::this_thread::sleep_for(600ms);
        engine.seek(3 * 44100 / 2);
        EXPECT_TRUE(engine.queueNext(second));
        std::this_thread::sleep_for(1900ms);
        EXPECT_EQ(engine.snapshot().file, second);
        engine.pause();
        std::this_thread::sleep_for(2600ms);
        engine.play();
        std::this_thread::sleep_for(600ms);
        watch.stop();
        const auto snap = engine.snapshot();
        EXPECT_FALSE(snap.error) << snap.errorDetail;
        EXPECT_GE(ThreadWatch::followed.exchange(0), 1U);
        const auto calls = watch.calls();
        for (const auto& [call, times] : calls.ours) ADD_FAILURE() << watched.name << ": " << times << " x " << call;
        for (const auto& [call, times] : calls.others) std::printf("%s: %zu x %s\n", watched.name, times, call.c_str());
    }
}

INSTANTIATE_TEST_SUITE_P(Routes, DeviceThreadHardware, ::testing::ValuesIn(heldRoutes),
                         [](const ::testing::TestParamInfo<HeldRoute>& route) { return std::string(route.param.name); });
INSTANTIATE_TEST_SUITE_P(Asio, DeviceThreadHardware,
                         ::testing::Values(HeldRoute{"ChordAsio", "Chord", Backend::Asio, [](Settings&) {}}),
                         [](const ::testing::TestParamInfo<HeldRoute>& route) { return std::string(route.param.name); });
