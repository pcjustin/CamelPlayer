// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// list-devices, play, play-queue, capture, gen-test-audio
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <thread>
#include <utility>

#include <nlohmann/json.hpp>

#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#endif

#include "Commands.h"
#include "Engine/decode/FormatProbe.h"
#include "Engine/PlaybackEngine.h"
#include "Engine/SamplePacker.h"
#include "OutputBridge/CaptureOutput.h"
#include "Tools/testaudio/TestAudio.h"
#include "Server/Playback/LocalServer.h"
#include "Server/Playback/Outputs.h"
#include "Common/util/Log.h"
#include "Common/platform/Console.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Threads.h"

using namespace camel;
using namespace camel::audio;

namespace camelcli {

namespace {

void printList(const char* title, const std::vector<DeviceEntry>& list) {
    std::printf("%s\n", title);
    if (list.empty()) std::puts("  (none)");
    for (size_t i = 0; i < list.size(); i++)
        std::printf("  [%zu] %s\n      id: %s\n", i, list[i].name.c_str(), list[i].id.c_str());
}

Settings settingsFromArgs(const Args& args) {
    Settings s = readSettingsForTool(settingsPath());
    if (auto v = option(args, "--backend")) {
        if (!backendFromId(*v, s.backend)) throw std::runtime_error("unknown backend");
    }
    if (auto v = option(args, "--device")) {
        if (!isLocalOutput(s.backend)) throw std::runtime_error("--device works with --backend wasapi, asio, ks or coreaudio");
        // index into the backend's device list, or a raw id
        std::vector<DeviceEntry> list = s.backend == Backend::Wasapi      ? listWasapiDevices()
                                        : s.backend == Backend::Asio      ? listAsioDrivers()
                                        : s.backend == Backend::CoreAudio ? listCoreAudioDevices()
                                                                          : listKsPins();
        std::string id = *v == "default" ? "" : *v;
        const auto digit = [](unsigned char c) { return std::isdigit(c) != 0; };
        if (!id.empty() && std::all_of(id.begin(), id.end(), digit) && std::stoul(id) < list.size()) id = list[std::stoul(id)].id;
        if (s.backend == Backend::Wasapi)
            s.wasapi.deviceId = id;
        else if (s.backend == Backend::Asio)
            s.asio.driverClsid = id;
        else if (s.backend == Backend::CoreAudio)
            s.coreaudio.deviceId = id;
        else
            s.ks.deviceId = id;
    }
    if (auto v = option(args, "--ks-mode")) {
        const std::string& m = *v;
        s.ks.mode = m == "rtevent"    ? KsMode::WaveRtEvent
                    : m == "rtpoll"   ? KsMode::WaveRtPoll
                    : m == "standard" ? KsMode::Standard
                                      : KsMode::Auto;
    }
    if (auto v = option(args, "--wasapi-poll")) s.wasapi.eventDriven = *v != "1";
    if (auto v = option(args, "--shared")) s.wasapi.shared = s.coreaudio.shared = *v == "1";
    if (auto v = option(args, "--convert")) s.convertWhenUnsupported = *v == "1";
    if (auto v = option(args, "--dsd")) {
        const DsdOutput d = *v == "dop" ? DsdOutput::Dop : *v == "pcm" ? DsdOutput::Pcm : DsdOutput::Native;
        s.asio.dsdOutput = d;
        s.ks.dsdOutput = s.wasapi.dsdOutput = s.coreaudio.dsdOutput = d == DsdOutput::Pcm ? d : DsdOutput::Dop;
    }
    if (auto v = option(args, "--dsd-rate"))
        s.wasapi.dsdPcmRate = s.asio.dsdPcmRate = s.ks.dsdPcmRate = s.coreaudio.dsdPcmRate = std::stoul(*v);
    if (auto v = option(args, "--convert-dsd")) s.convertDsdWhenUnsupported = *v == "1";
    if (auto v = option(args, "--format")) {
        auto t = sampleTypeFromId(*v);
        s.wasapi.sampleType = t;
        s.ks.sampleType = t;
    }
    if (auto v = option(args, "--rate"))
        s.wasapi.fixedRate = s.asio.fixedRate = s.ks.fixedRate = s.coreaudio.fixedRate = s.network.fixedRate = std::stoul(*v);
    if (auto v = option(args, "--poll-buffer")) s.wasapi.pollBufferMs = std::stod(*v);
    if (auto v = option(args, "--mmcss")) {
        const MmcssTask t = *v == "playback" ? MmcssTask::Playback : *v == "disabled" ? MmcssTask::Disabled : MmcssTask::ProAudio;
        s.wasapi.mmcssTask = s.ks.mmcssTask = t;
    }
    if (auto v = option(args, "--mmcss-priority")) {
        const MmcssPriority p = *v == "normal"     ? MmcssPriority::Normal
                                : *v == "critical" ? MmcssPriority::Critical
                                                   : MmcssPriority::High;
        s.wasapi.mmcssPriority = s.ks.mmcssPriority = p;
    }
    for (PlaybackTiming* t : {&s.wasapi.timing, &s.asio.timing, &s.ks.timing, &s.coreaudio.timing}) {
        if (auto v = option(args, "--predecode")) t->predecodeSeconds = std::stoul(*v);
        if (auto v = option(args, "--silence")) t->formatChangeSilenceMs = std::stoul(*v);
        if (auto v = option(args, "--release")) t->releaseAfterPauseSeconds = std::stoul(*v);
    }
    return s;
}

const char* stateName(PlayState s) {
    return s == PlayState::Playing ? "playing" : s == PlayState::Paused ? "paused" : "stopped";
}

void printSnapshot(const EngineSnapshot& s) {
    std::printf("\r%-8s %7.2f / %7.2f s", stateName(s.state), s.source ? framesToSeconds(s.position, s.source->sampleRate) : 0.0,
                s.source ? framesToSeconds(s.total, s.source->sampleRate) : 0.0);
    if (s.output)
        std::printf("  %s  %s  underruns %llu  %s   ", describe(*s.output).c_str(), s.outputStatus.mode.c_str(),
                    (unsigned long long)s.underruns, s.outputStatus.detail.c_str());
    if (s.error) std::printf("  [%s] %s", errorCodeName(*s.error), s.errorDetail.c_str());
    std::fflush(stdout);
}

} // namespace

int cmdListDevices(const Args&) {
    printList("WASAPI endpoints:", listWasapiDevices());
    printList("ASIO drivers:", listAsioDrivers());
    printList("Kernel Streaming pins:", listKsPins());
    printList("CoreAudio devices:", listCoreAudioDevices());
    return 0;
}

// play <file> [options] [--seconds N] [--seek S]: keys: space = pause/resume, s = +10 s, q = quit
int cmdPlay(const Args& args) {
    auto files = positional(args);
    if (files.empty()) {
        std::puts(
            "usage: play <file.flac> [--backend wasapi|asio|ks|coreaudio] [--device n|id] [--ks-mode "
            "auto|rtevent|rtpoll|standard]\n"
            "            [--format 16|24|24in32|32] [--shared 0|1] [--dsd native|dop|pcm] [--dsd-rate 88200|176400|352800]\n"
            "            [--convert-dsd 0|1] [--rate Hz] [--poll-buffer ms] [--mmcss proaudio|playback|disabled]\n"
            "            [--mmcss-priority normal|high|critical] [--predecode s] [--silence ms] [--release s]\n"
            "            [--seconds N] [--seek S]");
        return 2;
    }
    Settings s = settingsFromArgs(args);
    const auto file = pathFromUtf8(files[0]);
    std::printf("backend %s\n", backendName(s.backend));
    PlaybackEngine engine(s);
    engine.openAndPlay(file);
    engine.waitIdle();
    if (auto v = option(args, "--seek")) {
        auto snap = engine.snapshot();
        if (snap.source) engine.seek(secondsToFrames(std::stod(*v), snap.source->sampleRate));
    }
    double limit = option(args, "--seconds") ? std::stod(option(args, "--seconds").value()) : 1e9;
    const auto started = std::chrono::steady_clock::now();
    EngineSnapshot snap;
    for (;;) {
        engine.waitIdle();
        snap = engine.snapshot();
        printSnapshot(snap);
        if (snap.state == PlayState::Stopped || (snap.state == PlayState::Paused && snap.error)) break;
        if (std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() >= limit) break;
        if (const auto key = platform::pressedKey()) {
            if (key == 'q') break;
            if (key == ' ') engine.togglePause();
            if (key == 's' && snap.source) engine.seek(snap.position + 10ull * snap.source->sampleRate);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    engine.stop();
    engine.waitIdle();
    std::puts("");
    if (!snap.outputStatus.detail.empty()) std::printf("output: %s\n", snap.outputStatus.detail.c_str());
    return snap.error ? 1 : 0;
}

namespace {

// Counts device opens: a gapless queue opens the device once.
class CountingOutput final : public IOutput {
public:
    CountingOutput(std::unique_ptr<IOutput> inner, std::atomic<int>& opens) : inner_(std::move(inner)), opens_(opens) {
        inner_->setErrorHandler([this](const Error& e) { raiseError(e); });
        inner_->setRestartHandler([this] { raiseRestart(); });
    }
    bool supports(const DeviceFormat& f) override { return inner_->supports(f); }
    void open(const DeviceFormat& f, IRenderSource* source) override {
        ++opens_;
        inner_->open(f, source);
    }
    void start() override { inner_->start(); }
    void pause() override { inner_->pause(); }
    void close() override { inner_->close(); }
    OutputStatus status() const override { return inner_->status(); }

private:
    std::unique_ptr<IOutput> inner_;
    std::atomic<int>& opens_;
};

} // namespace

// play-queue <file>... [options]: plays the files as one Server queue and reports how often the device opened.
int cmdPlayQueue(const Args& args) {
    const auto files = positional(args);
    if (files.empty()) {
        std::puts("usage: play-queue <file.flac>... [--backend wasapi|asio|ks|coreaudio] [--device n|id]");
        return 2;
    }
    const Settings s = settingsFromArgs(args);
    std::printf("backend %s\n", backendName(s.backend));
    std::atomic<int> opens = 0;
    server::LocalServer server(
        s, {}, [&](const Settings& settings) { return std::make_unique<CountingOutput>(createOutput(settings), opens); });
    server::Command queue;
    queue.kind = server::CommandKind::QueueReplace;
    for (const auto& file : files) queue.sources.emplace_back(utf8Of(std::filesystem::absolute(pathFromUtf8(file))));
    server.submit(std::move(queue));
    server.waitIdle();
    const auto entries = server.snapshot().queue.entries;
    server::Snapshot snap;
    for (;;) {
        snap = server.snapshot();
        size_t index = 0;
        while (index < entries.size() && entries[index].id != snap.queueEntryId) ++index;
        const auto& p = snap.playback;
        std::printf("\rtrack %zu/%zu  %7.2f s  %-8s  device opens %d   ", index + 1, entries.size(),
                    p.source ? framesToSeconds(p.position, p.source->sampleRate) : 0.0,
                    p.state == server::PlaybackState::Playing  ? "playing"
                    : p.state == server::PlaybackState::Paused ? "paused"
                                                               : "stopped",
                    opens.load());
        std::fflush(stdout);
        if (p.state == server::PlaybackState::Stopped && (p.error || index + 1 == entries.size())) break;
        if (p.state == server::PlaybackState::Paused && p.error) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    std::puts("");
    if (snap.playback.error) std::printf("error: %s\n", snap.playback.errorDetail.c_str());
    std::printf("device opens: %d for %zu tracks\n", opens.load(), entries.size());
    return snap.playback.error ? 1 : 0;
}

namespace {

using Clock = std::chrono::steady_clock;

class Spread {
public:
    explicit Spread(uint64_t binNs) : binNs_(binNs) {}

    void add(Clock::duration time) noexcept {
        const auto ns = uint64_t(std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::nanoseconds>(time).count()));
        ++bins_[std::min<size_t>(ns / binNs_, bins_.size() - 1)];
        ++count_;
        longestNs_ = std::max(longestNs_, ns);
    }

    double msAt(double share) const {
        const auto wanted = uint64_t(std::ceil(share * double(count_)));
        uint64_t seen = 0;
        for (size_t bin = 0; bin < bins_.size() && count_; ++bin) {
            seen += bins_[bin];
            if (seen >= wanted && bin + 1 < bins_.size()) return double(std::min((bin + 1) * binNs_, longestNs_)) / 1e6;
        }
        return double(longestNs_) / 1e6;
    }

    nlohmann::json report() const {
        return {{"count", count_},
                {"medianMs", msAt(0.5)},
                {"p99Ms", msAt(0.99)},
                {"p999Ms", msAt(0.999)},
                {"longestMs", double(longestNs_) / 1e6}};
    }

private:
    uint64_t binNs_;
    std::array<uint32_t, 10'000> bins_{};
    uint64_t count_ = 0, longestNs_ = 0;
};

struct PositionStep {
    uint64_t call = 0;
    double seconds = 0, offMs = 0;
};

struct LateRequest {
    uint64_t call = 0;
    double afterMs = 0, periodMs = 0;
};

struct PaceStep {
    uint64_t call = 0;
    double ms = 0;
};

#ifdef __APPLE__
struct RenderThread {
    bool known = false, timeConstraint = false;
    double computationMs = 0, constraintMs = 0;
    int priority = 0;

    void followPriority() noexcept {}
    nlohmann::json report() const {
        return {{"timeConstraint", timeConstraint},
                {"computationMs", computationMs},
                {"constraintMs", constraintMs},
                {"priority", priority}};
    }
};
#else
struct RenderThread {
    bool known = false;
    int priority = 0, basePriority = 0, relativePriority = 0;
    uint64_t loweredRequests = 0;

    void followPriority() noexcept {
        if (platform::threadPriority().relative < 0) ++loweredRequests;
    }
    nlohmann::json report() const {
        return {{"priority", priority},
                {"basePriority", basePriority},
                {"relativePriority", relativePriority},
                {"loweredRequests", loweredRequests}};
    }
};
#endif

struct HandedOver {
    static constexpr uint64_t kKept = 256;
    struct Request {
        std::atomic<int64_t> began{0}, ended{0};
        std::atomic<double> seconds{0};
    };
    std::array<Request, kKept> requests;
    std::atomic<uint64_t> count{0};
    std::atomic<double> seconds{0};

    void add(Clock::time_point began, Clock::time_point ended, double at) noexcept {
        const uint64_t next = count.load(std::memory_order_relaxed);
        Request& request = requests[next % kKept];
        request.began.store(began.time_since_epoch().count(), std::memory_order_relaxed);
        request.ended.store(ended.time_since_epoch().count(), std::memory_order_relaxed);
        request.seconds.store(at, std::memory_order_relaxed);
        seconds.store(at, std::memory_order_relaxed);
        count.store(next + 1, std::memory_order_release);
    }

    std::optional<double> secondsAt(Clock::time_point time) const noexcept {
        const int64_t at = time.time_since_epoch().count();
        const uint64_t kept = std::min(count.load(std::memory_order_acquire), kKept - 1);
        const uint64_t newest = count.load(std::memory_order_acquire);
        for (uint64_t back = 1; back <= kept; ++back) {
            const Request& request = requests[(newest - back) % kKept];
            if (request.ended.load(std::memory_order_relaxed) < at) break;
            if (request.began.load(std::memory_order_relaxed) <= at) return request.seconds.load(std::memory_order_relaxed);
        }
        return std::nullopt;
    }
};

struct Timing {
    Spread took{1'000}, between{10'000};
    uint64_t calls = 0, asked = 0, given = 0, shortAtEnd = 0, shortBeforeEnd = 0, steps = 0, late = 0;
    uint64_t gapsInDeviceTime = 0;
    double largestShareOfPeriod = 0, longestGapInDeviceTimeMs = 0;
    std::array<PositionStep, 32> firstSteps{};
    std::array<LateRequest, 32> firstLate{};
    std::array<PaceStep, 32> firstPaceSteps{};
    uint64_t paceSteps = 0;
    double largestPaceStepMs = 0;
    std::array<uint64_t, 32> firstShortBeforeEnd{};
    Clock::duration longestStretch{};
    uint64_t framesInLongestStretch = 0;
    uint32_t rateOfLongestStretch = 0;
    RenderThread thread;
};

#ifdef __APPLE__
RenderThread thisThread() noexcept {
    RenderThread thread;
    thread_time_constraint_policy_data_t policy{};
    mach_msg_type_number_t count = THREAD_TIME_CONSTRAINT_POLICY_COUNT;
    boolean_t standard = 0;
    mach_timebase_info_data_t base{};
    sched_param scheduling{};
    int scheduler = 0;
    if (thread_policy_get(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                          reinterpret_cast<thread_policy_t>(&policy), &count, &standard) != KERN_SUCCESS ||
        mach_timebase_info(&base) != KERN_SUCCESS || pthread_getschedparam(pthread_self(), &scheduler, &scheduling) != 0)
        return thread;
    const double msATick = double(base.numer) / double(base.denom) / 1e6;
    thread.known = true;
    thread.timeConstraint = standard == 0;
    thread.computationMs = double(policy.computation) * msATick;
    thread.constraintMs = double(policy.constraint) * msATick;
    thread.priority = scheduling.sched_priority;
    return thread;
}
#else
RenderThread thisThread() noexcept {
    const auto priority = platform::threadPriority();
    RenderThread thread;
    thread.known = priority.known;
    thread.priority = priority.now;
    thread.basePriority = priority.base;
    thread.relativePriority = priority.relative;
    return thread;
}
#endif

constexpr uint64_t kCallsBeforeTheDeviceRuns = 16;
constexpr double kPaceStepMs = 5.0;
constexpr auto kSameWake = std::chrono::milliseconds(1);

class TimedOutput final : public IOutput, private IRenderSource {
public:
    TimedOutput(std::unique_ptr<IOutput> inner, Timing& timing, HandedOver& handed)
        : inner_(std::move(inner)), timing_(timing), handed_(handed) {
        inner_->setErrorHandler([this](const Error& e) { raiseError(e); });
        inner_->setRestartHandler([this] { raiseRestart(); });
    }
    bool supports(const DeviceFormat& f) override { return inner_->supports(f); }
    void open(const DeviceFormat& f, IRenderSource* source) override {
        source_ = source;
        rate_ = f.sampleRate;
        fresh_ = true;
        inner_->open(f, this);
        open_ = true;
    }
    void start() override {
        fresh_ = true;
        inner_->start();
    }
    void pause() override { inner_->pause(); }
    void close() override {
        if (std::exchange(open_, false)) {
            const OutputStatus status = inner_->status();
            timing_.gapsInDeviceTime += status.lateCallbacks;
            timing_.longestGapInDeviceTimeMs = std::max(timing_.longestGapInDeviceTimeMs, status.longestGapMs);
        }
        inner_->close();
    }
    OutputStatus status() const override { return inner_->status(); }
    bool gapless() const override { return inner_->gapless(); }
    IOutput* device() override { return inner_->device(); }

private:
    size_t render(uint8_t* dst, size_t frames) noexcept override {
        const auto began = Clock::now();
        const size_t got = source_->render(dst, frames);
        const auto ended = Clock::now();
        Timing& t = timing_;
        const bool fresh = fresh_.exchange(false);
        if (t.calls == kCallsBeforeTheDeviceRuns) t.thread = thisThread();
        t.thread.followPriority();
        ++t.calls;
        t.asked += frames;
        t.given += got;
        t.took.add(ended - began);
        if (frames)
            t.largestShareOfPeriod =
                std::max(t.largestShareOfPeriod, std::chrono::duration<double>(ended - began).count() * rate_ / double(frames));
        if (got < frames && source_->renderEnded()) ++t.shortAtEnd;
        if (got < frames && !source_->renderEnded()) {
            if (t.shortBeforeEnd < t.firstShortBeforeEnd.size()) t.firstShortBeforeEnd[t.shortBeforeEnd] = t.calls;
            ++t.shortBeforeEnd;
        }
        if (fresh) {
            stretchBegan_ = began;
            stretchFrames_ = 0;
            paceSeconds_ = 0;
        } else {
            if (began - lastBegan_ > kSameWake) followPace(std::chrono::duration<double>(began - stretchBegan_).count());
            t.between.add(began - lastBegan_);
            const double after = std::chrono::duration<double, std::milli>(began - lastBegan_).count();
            const double period = double(lastFrames_) * 1000.0 / rate_;
            if (after > period * 1.5) {
                if (t.late < t.firstLate.size()) t.firstLate[t.late] = {t.calls, after, period};
                ++t.late;
            }
            if (began - stretchBegan_ > t.longestStretch) {
                t.longestStretch = began - stretchBegan_;
                t.framesInLongestStretch = stretchFrames_;
                t.rateOfLongestStretch = rate_;
            }
        }
        stretchFrames_ += frames;
        lastBegan_ = began;
        lastFrames_ = frames;
        RenderedPoint point;
        if (source_->renderedPoint(point)) {
            const double off = point.seconds - last_.seconds - double(got) / rate_;
            if (!fresh && point.track == last_.track && source_->boundaryInLastRender() == kNoBoundary &&
                std::abs(off) * rate_ > 0.5) {
                if (t.steps < t.firstSteps.size()) t.firstSteps[t.steps] = {t.calls, point.seconds, off * 1000.0};
                ++t.steps;
            }
            last_ = point;
            handed_.add(began, ended, point.seconds);
        }
        return got;
    }
    void followPace(double elapsed) noexcept {
        const double behindMs = (elapsed - double(stretchFrames_) / rate_) * 1000.0;
        if (elapsed < double(paceSeconds_ + 1)) {
            leastBehindMs_ = std::min(leastBehindMs_, behindMs);
            return;
        }
        Timing& t = timing_;
        const double step = leastBehindMs_ - leastBehindBeforeMs_;
        if (paceSeconds_ >= 2 && std::abs(step) > std::abs(t.largestPaceStepMs)) t.largestPaceStepMs = step;
        if (paceSeconds_ >= 2 && std::abs(step) > kPaceStepMs) {
            if (t.paceSteps < t.firstPaceSteps.size()) t.firstPaceSteps[t.paceSteps] = {t.calls, step};
            ++t.paceSteps;
        }
        leastBehindBeforeMs_ = leastBehindMs_;
        leastBehindMs_ = behindMs;
        paceSeconds_ = uint64_t(elapsed);
    }
    bool writesSilence() const noexcept override { return source_->writesSilence(); }
    size_t boundaryInLastRender() const noexcept override { return source_->boundaryInLastRender(); }
    bool renderEnded() const noexcept override { return source_->renderEnded(); }
    bool renderedPoint(RenderedPoint& point) const noexcept override { return source_->renderedPoint(point); }
    StreamTrack streamTrack() const override { return source_->streamTrack(); }
    std::optional<StreamTrack> nextStreamTrack() const override { return source_->nextStreamTrack(); }

    std::unique_ptr<IOutput> inner_;
    Timing& timing_;
    HandedOver& handed_;
    IRenderSource* source_ = nullptr;
    uint32_t rate_ = 1;
    bool open_ = false;
    std::atomic<bool> fresh_{true};
    Clock::time_point lastBegan_, stretchBegan_;
    uint64_t stretchFrames_ = 0, lastFrames_ = 0, paceSeconds_ = 0;
    double leastBehindMs_ = 0, leastBehindBeforeMs_ = 0;
    RenderedPoint last_;
};

void playTo(server::LocalServer& server, Backend backend, const std::string& player, const Settings& wanted) {
    for (int tries = 0; tries < 150; ++tries) {
        server::Command refresh;
        refresh.kind = server::CommandKind::RefreshDevices;
        server.submit(std::move(refresh));
        server.waitIdle();
        const auto snap = server.snapshot();
        const auto& players = backend == Backend::Network ? snap.devices.network : snap.devices.airplay;
        const auto found = std::ranges::find_if(players, [&](const auto& p) { return p.id == player || p.name == player; });
        if (found != players.end()) {
            Settings chosen = server::nativeSettings(snap.settings);
            server::selectOutput(chosen, backend, found->id, snap.devices);
            chosen.volume = wanted.volume;
            chosen.network.fixedRate = wanted.network.fixedRate;
            server::Command apply;
            apply.kind = server::CommandKind::ApplySettings;
            apply.settings = server::settingsDto(chosen);
            server.submit(std::move(apply));
            server.waitIdle();
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    throw std::runtime_error("the player was not found");
}

} // namespace

int cmdTiming(const Args& args) {
    const auto files = positional(args);
    const auto seconds = option(args, "--seconds");
    if (files.empty() || !seconds) {
        std::puts("usage: timing <file>... --seconds N [--jumps N] [--out results.json] [--player name|id] [--airplay name|id] "
                  "[--log dir] "
                  "[play's device options]");
        return 2;
    }
    if (const auto directory = option(args, "--log")) log::init(pathFromUtf8(*directory), "timing");
    const Settings s = settingsFromArgs(args);
    const double limit = std::stod(*seconds);
    const int jumps = option(args, "--jumps") ? std::stoi(option(args, "--jumps").value()) : 0;
    Timing timing;
    HandedOver handed;
    Spread shownOff{10'000}, stampedOff{1'000}, stampAge{10'000}, paceOff{10'000};
    uint64_t pacedEntry = 0, pacedPosition = 0;
    Clock::time_point pacedAt;
    bool paced = false;
    double paceMostOff = 0, paceMostOffAt = 0;
    uint64_t stampsUnmatched = 0;
    server::PlaybackSnapshot seen, open;
    uint64_t underruns = 0, transitions = 0, positionWentBack = 0, position = 0;
    Clock::duration positionStoodStill{};
    bool positionMoved = false;
    auto positionMovedAt = Clock::now();
    nlohmann::json positionsBack = nlohmann::json::array();
    {
        server::LocalServer server(s, {}, [&](const Settings& settings) {
            return std::make_unique<TimedOutput>(createOutput(settings), timing, handed);
        });
        if (const auto player = option(args, "--player")) playTo(server, Backend::Network, *player, s);
        if (const auto receiver = option(args, "--airplay")) playTo(server, Backend::AirPlay, *receiver, s);
        server::Command queue;
        queue.kind = server::CommandKind::QueueReplace;
        for (const auto& file : files) queue.sources.emplace_back(utf8Of(std::filesystem::absolute(pathFromUtf8(file))));
        server.submit(std::move(queue));
        server.waitIdle();
        const auto entries = server.snapshot().queue.entries;
        const auto started = Clock::now();
        uint64_t entry = 0;
        for (int jumped = 0;;) {
            const auto snap = server.snapshot();
            seen = snap.playback;
            const double elapsed = std::chrono::duration<double>(Clock::now() - started).count();
            if (seen.output) open = seen;
            underruns = std::max(underruns, seen.underruns);
            if (snap.queueEntryId != entry) {
                entry = snap.queueEntryId;
                ++transitions;
            }
            if (seen.state == server::PlaybackState::Playing && seen.position == position) {
                if (positionMoved) positionStoodStill = std::max(positionStoodStill, Clock::now() - positionMovedAt);
            } else {
                positionMoved = positionMoved || seen.state == server::PlaybackState::Playing;
                if (seen.state == server::PlaybackState::Playing && seen.position < position) {
                    if (++positionWentBack <= 8)
                        positionsBack.push_back({{"seconds", elapsed}, {"from", position}, {"to", seen.position}});
                }
                position = seen.position;
                positionMovedAt = Clock::now();
            }
            if (seen.state == server::PlaybackState::Playing && seen.source)
                shownOff.add(std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(
                    std::abs(framesToSeconds(seen.position, seen.source->sampleRate) - handed.seconds.load()))));
            const bool stamped = seen.state == server::PlaybackState::Playing && seen.source && seen.positionAt.known();
            if (stamped && positionMoved) stampAge.add(Clock::now() - seen.positionAt.time);
            const bool advanced =
                stamped && pacedEntry == entry && seen.position > pacedPosition && seen.positionAt.time > pacedAt;
            if (advanced && paced) {
                const double off = std::abs(framesToSeconds(seen.position - pacedPosition, seen.source->sampleRate) -
                                            std::chrono::duration<double>(seen.positionAt.time - pacedAt).count());
                paceOff.add(std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(off)));
                if (off > paceMostOff) {
                    paceMostOff = off;
                    paceMostOffAt = elapsed;
                }
            }
            if (stamped && (advanced || seen.position != pacedPosition || pacedEntry != entry)) {
                paced = advanced;
                pacedEntry = entry;
                pacedPosition = seen.position;
                pacedAt = seen.positionAt.time;
            }
            if (seen.state != server::PlaybackState::Playing && (seen.error || entries.empty() || entry == entries.back().id))
                break;
            if (elapsed >= limit) break;
            if (jumped < jumps && elapsed >= limit * (jumped + 1) / (jumps + 1)) {
                server::Command jump;
                jump.kind = server::CommandKind::Seek;
                jump.frame = seen.total / uint64_t(jumps + 1) * uint64_t(jumps - jumped);
                server.submit(std::move(jump));
                ++jumped;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            if (!stamped) continue;
            if (const auto then = handed.secondsAt(seen.positionAt.time))
                stampedOff.add(std::chrono::duration_cast<Clock::duration>(
                    std::chrono::duration<double>(std::abs(framesToSeconds(seen.position, seen.source->sampleRate) - *then))));
            else
                ++stampsUnmatched;
        }
        server.submit(server::Command{});
        server.waitIdle();
    }
    const Timing& t = timing;
    const double stretch = std::chrono::duration<double>(t.longestStretch).count();
    nlohmann::json steps = nlohmann::json::array();
    for (size_t i = 0; i < std::min<uint64_t>(t.steps, t.firstSteps.size()); ++i)
        steps.push_back({{"call", t.firstSteps[i].call}, {"seconds", t.firstSteps[i].seconds}, {"offMs", t.firstSteps[i].offMs}});
    nlohmann::json shortRequests = nlohmann::json::array();
    for (size_t i = 0; i < std::min<uint64_t>(t.shortBeforeEnd, t.firstShortBeforeEnd.size()); ++i)
        shortRequests.push_back(t.firstShortBeforeEnd[i]);
    nlohmann::json late = nlohmann::json::array();
    for (size_t i = 0; i < std::min<uint64_t>(t.late, t.firstLate.size()); ++i)
        late.push_back(
            {{"call", t.firstLate[i].call}, {"afterMs", t.firstLate[i].afterMs}, {"periodMs", t.firstLate[i].periodMs}});
    nlohmann::json paceSteps = nlohmann::json::array();
    for (size_t i = 0; i < std::min<uint64_t>(t.paceSteps, t.firstPaceSteps.size()); ++i)
        paceSteps.push_back({{"call", t.firstPaceSteps[i].call}, {"ms", t.firstPaceSteps[i].ms}});
    nlohmann::json report{
        {"files", files.size()},
        {"tracksStarted", transitions},
        {"output", open.output ? describe(*open.output) : std::string()},
        {"mode", open.outputMode},
        {"detail", open.outputDetail},
        {"bitPerfect", open.bitPerfect()},
        {"bufferFrames", open.bufferFrames},
        {"calls", t.calls},
        {"framesAsked", t.asked},
        {"framesGiven", t.given},
        {"shortBeforeEnd", t.shortBeforeEnd},
        {"firstShortBeforeEnd", shortRequests},
        {"shortAtEnd", t.shortAtEnd},
        {"underruns", underruns},
        {"tookMs", t.took.report()},
        {"betweenMs", t.between.report()},
        {"largestShareOfPeriod", t.largestShareOfPeriod},
        {"gapsInDeviceTime", t.gapsInDeviceTime},
        {"longestGapInDeviceTimeMs", t.longestGapInDeviceTimeMs},
        {"lateRequests", t.late},
        {"firstLateRequests", late},
        {"paceSteps", t.paceSteps},
        {"firstPaceSteps", paceSteps},
        {"largestPaceStepMs", t.largestPaceStepMs},
        {"positionSteps", t.steps},
        {"firstPositionSteps", steps},
        {"longestStretchSeconds", stretch},
        {"paceOffPpm", stretch > 0 && t.rateOfLongestStretch
                           ? (double(t.framesInLongestStretch) / stretch / t.rateOfLongestStretch - 1.0) * 1e6
                           : 0.0},
        {"shownOffMs", shownOff.report()},
        {"stampedOffMs", stampedOff.report()},
        {"stampsUnmatched", stampsUnmatched},
        {"positionPaceOffMs", paceOff.report()},
        {"positionPaceMostOffAtSeconds", paceMostOffAt},
        {"stampAgeMs", stampAge.report()},
        {"positionWentBack", positionWentBack},
        {"firstPositionsBack", positionsBack},
        {"positionStoodStillMs", std::chrono::duration<double, std::milli>(positionStoodStill).count()},
        {"error", seen.error ? seen.errorDetail : std::string()},
    };
    if (t.thread.known) report["thread"] = t.thread.report();
    std::puts(report.dump(2).c_str());
    if (auto out = option(args, "--out")) std::ofstream(pathFromUtf8(*out), std::ios::binary) << report.dump(2);
    return seen.error ? 1 : 0;
}

int cmdCapture(const Args& args) {
    auto pos = positional(args);
    if (pos.size() < 2) {
        std::puts("usage: capture <file.flac> <out.raw> [--accept 16,24,24in32,32]");
        return 2;
    }
    Settings s = settingsFromArgs(args);
    std::vector<SampleType> accept;
    if (auto v = option(args, "--accept")) {
        const std::string& list = *v;
        size_t at = 0;
        while (at <= list.size()) {
            size_t comma = list.find(',', at);
            if (auto t = sampleTypeFromId(list.substr(at, comma - at))) accept.push_back(*t);
            if (comma == std::string::npos) break;
            at = comma + 1;
        }
    }
    CaptureOptions co;
    const auto file = pathFromUtf8(pos[0]);
    co.file = pathFromUtf8(pos[1]);
    if (!accept.empty())
        co.accepts = [accept](const DeviceFormat& f) { return std::find(accept.begin(), accept.end(), f.type) != accept.end(); };
    PlaybackEngine engine(s, [&](const Settings&) { return createCaptureOutput(co); });
    engine.openAndPlay(file);
    engine.waitIdle();
    engine.waitForState(PlayState::Stopped, std::chrono::minutes(10));
    auto snap = engine.snapshot();
    if (snap.error) {
        std::printf("engine error: [%s] %s\n", errorCodeName(*snap.error), snap.errorDetail.c_str());
        return 1;
    }
    // The format the engine picked is not in the snapshot after the stream closed; recompute it.
    auto ref = testaudio::referenceDecode(file);
    if (!ref.error.empty()) {
        std::printf("reference decode: %s\n", ref.error.c_str());
        return 1;
    }
    if (ref.info.md5 && !ref.md5Ok) {
        std::puts("reference decode: STREAMINFO MD5 mismatch");
        return 1;
    }
    std::ifstream in(co.file, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
    SampleType type = SampleType::Int32;
    for (SampleType t : {SampleType::Int16, SampleType::Int24, SampleType::Int24In32, SampleType::Int32}) {
        if (!canCarryBitPerfect(t, ref.info.bitsPerSample)) continue;
        if (!accept.empty() && std::find(accept.begin(), accept.end(), t) == accept.end()) continue;
        type = t;
        break;
    }
    const size_t count = bytes.size() / bytesPerSample(type);
    std::vector<int32_t> got(count);
    unpackSamples(bytes.data(), count, ref.info.bitsPerSample, type, got.data());
    bool same = got == ref.samples;
    std::printf("%s: %s as %s, %zu samples captured, reference %zu -> %s\n", pos[0].c_str(), "capture", sampleTypeName(type),
                count, ref.samples.size(), same ? "BIT-IDENTICAL" : "DIFFERENT");
    return same ? 0 : 1;
}

int cmdGenTestAudio(const Args& args) {
    if (auto db = option(args, "--tone")) { // gen-test-audio <dir> --tone -40 --rate 96000 --bits 24
        auto pos = positional(args);
        std::filesystem::path dir = pos.empty() ? std::filesystem::path(L"build\\testaudio") : pathFromUtf8(pos[0]);
        testaudio::GenSpec s{"", 96000, 24, 2, 10.0};
        s.toneDb = std::stod(*db);
        if (auto v = option(args, "--rate")) s.sampleRate = uint32_t(std::stoul(*v));
        if (auto v = option(args, "--bits")) s.bits = uint32_t(std::stoul(*v));
        if (auto v = option(args, "--seconds")) s.seconds = std::stod(*v);
        s.name = "tone" + std::to_string(int(s.toneDb)) + "dB-" + std::to_string(s.bits) + "-" + std::to_string(s.sampleRate);
        auto p = dir / (s.name + ".flac");
        testaudio::writeFlac(p, s);
        std::printf("%s\n", utf8Of(p).c_str());
        return 0;
    }
    auto pos = positional(args);
    std::filesystem::path dir = pos.empty() ? std::filesystem::path(L"build\\testaudio") : pathFromUtf8(pos[0]);
    double seconds = option(args, "--seconds") ? std::stod(option(args, "--seconds").value()) : 10.0;
    for (auto& p : testaudio::generateAll(dir, seconds))
        std::printf("%s  %llu bytes\n", utf8Of(p).c_str(), (unsigned long long)std::filesystem::file_size(p));
    return 0;
}

// split-flac <file.flac> <parts> <dir>: cuts one track into consecutive FLAC files, for listening to gapless seams.
int cmdSplitFlac(const Args& args) {
    const auto pos = positional(args);
    if (pos.size() < 3) {
        std::puts("usage: split-flac <file.flac> <parts> <dir>");
        return 2;
    }
    const auto reference = testaudio::referenceDecode(pathFromUtf8(pos[0]));
    if (!reference.error.empty()) throw std::runtime_error("cannot decode: " + reference.error);
    const size_t parts = std::stoul(pos[1]);
    const size_t channels = reference.info.channels;
    const size_t frames = reference.samples.size() / channels;
    if (!parts || parts > frames) throw std::runtime_error("invalid part count");
    const std::filesystem::path dir = pathFromUtf8(pos[2]);
    const auto stem = utf8Of(pathFromUtf8(pos[0]).stem());
    for (size_t i = 0; i < parts; ++i) {
        const size_t first = frames * i / parts, last = frames * (i + 1) / parts;
        const std::vector<int32_t> part(reference.samples.begin() + std::ptrdiff_t(first * channels),
                                        reference.samples.begin() + std::ptrdiff_t(last * channels));
        const auto path = dir / pathFromUtf8(stem + "-part" + std::to_string(i + 1) + ".flac");
        testaudio::writeFlacSamples(path, part, reference.info.sampleRate, reference.info.bitsPerSample, uint32_t(channels));
        std::printf("%s  %.2f s\n", utf8Of(path).c_str(), double(last - first) / reference.info.sampleRate);
    }
    return 0;
}

} // namespace camelcli
