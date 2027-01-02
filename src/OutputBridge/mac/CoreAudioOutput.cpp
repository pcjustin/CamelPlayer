// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "OutputBridge/CoreAudioOutput.h"

#include <AudioToolbox/AudioHardwareService.h>
#include <Block.h>
#include <CoreAudio/CoreAudio.h>
#include <dispatch/dispatch.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "Common/util/Log.h"
#include "OutputBridge/DeviceTime.h"
#include "OutputBridge/DeviceWatcher.h"

namespace camel::audio {
namespace {

AudioObjectPropertyAddress address(AudioObjectPropertySelector selector,
                                   AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    return {selector, scope, kAudioObjectPropertyElementMain};
}

template <class T> std::optional<T> get(AudioObjectID object, AudioObjectPropertyAddress a) {
    T value{};
    UInt32 size = sizeof(T);
    if (AudioObjectGetPropertyData(object, &a, 0, nullptr, &size, static_cast<void*>(&value)) != noErr) return std::nullopt;
    return value;
}

template <class T> OSStatus set(AudioObjectID object, AudioObjectPropertyAddress a, const T& value) {
    return AudioObjectSetPropertyData(object, &a, 0, nullptr, sizeof value, &value);
}

template <class T> std::vector<T> getArray(AudioObjectID object, AudioObjectPropertyAddress a) {
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(object, &a, 0, nullptr, &size) != noErr) return {};
    std::vector<T> values(size / sizeof(T));
    if (AudioObjectGetPropertyData(object, &a, 0, nullptr, &size, values.data()) != noErr) return {};
    values.resize(size / sizeof(T));
    return values;
}

std::string text(AudioObjectID object, AudioObjectPropertySelector selector) {
    const auto value = get<CFStringRef>(object, address(selector));
    if (!value || !*value) return {};
    std::string out(size_t(CFStringGetMaximumSizeForEncoding(CFStringGetLength(*value), kCFStringEncodingUTF8)) + 1, '\0');
    if (!CFStringGetCString(*value, out.data(), CFIndex(out.size()), kCFStringEncodingUTF8)) out.clear();
    CFRelease(*value);
    out.resize(strlen(out.c_str()));
    return out;
}

std::vector<AudioStreamID> outputStreams(AudioObjectID device) {
    return getArray<AudioStreamID>(device, address(kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput));
}

std::vector<AudioObjectID> outputDevices() {
    auto devices = getArray<AudioObjectID>(kAudioObjectSystemObject, address(kAudioHardwarePropertyDevices));
    std::erase_if(devices, [](AudioObjectID d) { return outputStreams(d).empty(); });
    return devices;
}

AudioObjectID systemDefault() {
    return get<AudioObjectID>(kAudioObjectSystemObject, address(kAudioHardwarePropertyDefaultOutputDevice))
        .value_or(kAudioObjectUnknown);
}

class HeldDefault {
public:
    constexpr HeldDefault() noexcept = default;

    AudioObjectID device() {
        std::lock_guard lock(mutex_);
        const AudioObjectID now = systemDefault();
        if (held_ != kAudioObjectUnknown && outputStreams(held_).empty()) held_ = kAudioObjectUnknown;
        if (held_ == kAudioObjectUnknown) return now;
        if (now == held_ || now == standIn_) return held_;
        if (std::chrono::steady_clock::now() - hogChanged_ < std::chrono::seconds(1) || outputStreams(standIn_).empty()) {
            standIn_ = now;
            return held_;
        }
        held_ = kAudioObjectUnknown;
        return now;
    }
    void holding(AudioObjectID device) {
        std::lock_guard lock(mutex_);
        hogChanged_ = std::chrono::steady_clock::now();
        if (held_ != kAudioObjectUnknown || systemDefault() != device) return;
        held_ = device;
        standIn_ = kAudioObjectUnknown;
    }
    bool givingBack(AudioObjectID device) {
        std::lock_guard lock(mutex_);
        hogChanged_ = std::chrono::steady_clock::now();
        return held_ == device;
    }
    void returned() {
        std::lock_guard lock(mutex_);
        held_ = kAudioObjectUnknown;
    }

private:
    std::mutex mutex_;
    AudioObjectID held_ = kAudioObjectUnknown, standIn_ = kAudioObjectUnknown;
    std::chrono::steady_clock::time_point hogChanged_;
};
constinit HeldDefault heldDefault;

AudioObjectID defaultDevice() {
    return heldDefault.device();
}

AudioObjectID findDevice(const std::string& uid) {
    if (uid.empty()) {
        const AudioObjectID d = defaultDevice();
        if (d == kAudioObjectUnknown || outputStreams(d).empty())
            throw Error(ErrorCode::DeviceNotFound, "no default output device");
        return d;
    }
    for (const AudioObjectID d : outputDevices())
        if (text(d, kAudioDevicePropertyDeviceUID) == uid) return d;
    throw Error(ErrorCode::DeviceNotFound, "CoreAudio device not connected");
}

bool fits(const AudioStreamBasicDescription& d, SampleType t) {
    const UInt32 flags = d.mFormatFlags;
    if (d.mFormatID != kAudioFormatLinearPCM || (flags & (kAudioFormatFlagIsBigEndian | kAudioFormatFlagIsNonInterleaved)) ||
        !d.mChannelsPerFrame)
        return false;
    const UInt32 bytes = d.mBytesPerFrame / d.mChannelsPerFrame, bits = d.mBitsPerChannel;
    if (t == SampleType::Float32) return (flags & kAudioFormatFlagIsFloat) && bits == 32 && bytes == 4;
    if (!(flags & kAudioFormatFlagIsSignedInteger)) return false;
    switch (t) {
    case SampleType::Int16:
        return bits == 16 && bytes == 2;
    case SampleType::Int24:
        return bits == 24 && bytes == 3;
    case SampleType::Int24In32:
        return bytes == 4 && (bits == 32 || (bits == 24 && (flags & kAudioFormatFlagIsAlignedHigh)));
    case SampleType::Int32:
        return bits == 32 && bytes == 4;
    default:
        return false;
    }
}

std::optional<AudioStreamBasicDescription> exclusiveFormat(AudioStreamID stream, const DeviceFormat& f) {
    if (f.type == SampleType::Dsd8) return std::nullopt;
    const bool floating = f.type == SampleType::Float32;
    for (const auto& r :
         getArray<AudioStreamRangedDescription>(stream, address(floating ? kAudioStreamPropertyAvailableVirtualFormats
                                                                         : kAudioStreamPropertyAvailablePhysicalFormats))) {
        AudioStreamBasicDescription d = r.mFormat;
        if (f.sampleRate < r.mSampleRateRange.mMinimum || f.sampleRate > r.mSampleRateRange.mMaximum ||
            d.mChannelsPerFrame != f.channels || !fits(d, f.type) ||
            (!floating && !(d.mFormatFlags & kAudioFormatFlagIsNonMixable)))
            continue;
        d.mSampleRate = f.sampleRate;
        return d;
    }
    return std::nullopt;
}

bool sameFormat(const AudioStreamBasicDescription& a, const AudioStreamBasicDescription& b) {
    return a.mSampleRate == b.mSampleRate && a.mFormatFlags == b.mFormatFlags && a.mBitsPerChannel == b.mBitsPerChannel &&
           a.mBytesPerFrame == b.mBytesPerFrame && a.mChannelsPerFrame == b.mChannelsPerFrame;
}

template <class F> bool waitFor(F done, int tries = 500) {
    for (int i = 0; i < tries && !done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return done();
}

std::string describe(const AudioStreamBasicDescription& d) {
    char out[64];
    snprintf(out, sizeof out, "%u-bit %s at %g kHz", unsigned(d.mBitsPerChannel),
             (d.mFormatFlags & kAudioFormatFlagIsFloat) ? "float" : "integer", d.mSampleRate / 1000);
    return out;
}

pid_t hogOwner(AudioObjectID device) {
    return get<pid_t>(device, address(kAudioDevicePropertyHogMode)).value_or(-1);
}

std::mutex hogMutex;

struct BorrowedFormat {
    AudioObjectID device;
    AudioStreamID stream;
    AudioStreamBasicDescription before;
    double playedRate;
    uint64_t opening;
};

std::vector<BorrowedFormat>& borrowedFormats() {
    static auto* const formats = new std::vector<BorrowedFormat>;
    return *formats;
}

uint64_t borrowFormat(AudioObjectID device, AudioStreamID stream, double rate) {
    static uint64_t openings = 0;
    auto& formats = borrowedFormats();
    auto borrowed = std::ranges::find(formats, device, &BorrowedFormat::device);
    if (borrowed == formats.end()) {
        const auto before = get<AudioStreamBasicDescription>(stream, address(kAudioStreamPropertyPhysicalFormat));
        if (!before) return 0;
        borrowed = formats.insert(formats.end(), {device, stream, *before, rate, 0});
    }
    borrowed->playedRate = rate;
    return borrowed->opening = ++openings;
}

void giveFormatBack(uint64_t opening) {
    std::lock_guard lock(hogMutex);
    auto& formats = borrowedFormats();
    const auto found = std::ranges::find(formats, opening, &BorrowedFormat::opening);
    if (found == formats.end()) return;
    const BorrowedFormat borrowed = *found;
    formats.erase(found);
    const bool changedElsewhere =
        get<Float64>(borrowed.device, address(kAudioDevicePropertyNominalSampleRate)) != borrowed.playedRate;
    if (changedElsewhere || hogOwner(borrowed.device) != -1) return;
    const auto isBack = [&] {
        const auto now = get<AudioStreamBasicDescription>(borrowed.stream, address(kAudioStreamPropertyPhysicalFormat));
        return now && sameFormat(*now, borrowed.before);
    };
    if (isBack()) return;
    set(borrowed.stream, address(kAudioStreamPropertyPhysicalFormat), borrowed.before);
    if (waitFor(isBack, 100))
        log::info("coreaudio: device back at %s", describe(borrowed.before).c_str());
    else
        log::warn("coreaudio: device did not go back to %s", describe(borrowed.before).c_str());
}

void giveFormatBackUnlessReopened(uint64_t opening) {
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
      giveFormatBack(opening);
    });
}

class Listener final : public DeviceWatcher {
public:
    Listener(AudioObjectID object, std::initializer_list<AudioObjectPropertySelector> selectors, std::function<void()> onChange,
             AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal)
        : object_(object), onChange_(std::move(onChange)),
          queue_(dispatch_queue_create("camel.coreaudio", DISPATCH_QUEUE_SERIAL)),
          block_(Block_copy(^(UInt32, const AudioObjectPropertyAddress*) {
            onChange_();
          })) {
        for (const auto selector : selectors) {
            addresses_.push_back(address(selector, scope));
            AudioObjectAddPropertyListenerBlock(object_, &addresses_.back(), queue_, block_);
        }
    }
    ~Listener() override {
        for (const auto& a : addresses_) AudioObjectRemovePropertyListenerBlock(object_, &a, queue_, block_);
        dispatch_sync(queue_, ^{
                      });
        Block_release(block_);
        dispatch_release(queue_);
    }
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;

private:
    AudioObjectID object_;
    std::function<void()> onChange_;
    dispatch_queue_t queue_;
    AudioObjectPropertyListenerBlock block_;
    std::vector<AudioObjectPropertyAddress> addresses_;
};

class CoreAudioOutput final : public IOutput {
public:
    explicit CoreAudioOutput(CoreAudioSettings s) : cfg_(std::move(s)) {}
    ~CoreAudioOutput() override {
        close();
        giveFormatBack(opening_);
    }

    bool supports(const DeviceFormat& f) override {
        const AudioObjectID device = findDevice(cfg_.deviceId);
        const auto streams = outputStreams(device);
        if (streams.empty()) return false;
        if (!cfg_.shared) {
            const auto hog = address(kAudioDevicePropertyHogMode);
            return AudioObjectHasProperty(device, &hog) && exclusiveFormat(streams[0], f).has_value();
        }
        const auto current = get<AudioStreamBasicDescription>(streams[0], address(kAudioStreamPropertyVirtualFormat));
        return current && fits(*current, SampleType::Float32) && f.type == SampleType::Float32 &&
               f.channels == current->mChannelsPerFrame &&
               f.sampleRate == get<Float64>(device, address(kAudioDevicePropertyNominalSampleRate)).value_or(0);
    }

    void open(const DeviceFormat& f, IRenderSource* source) override {
        close();
        fmt_ = f;
        source_ = source;
        raised_ = false;
        deviceTime_.reset();
        device_ = findDevice(cfg_.deviceId);
        try {
            const auto streams = outputStreams(device_);
            if (streams.empty()) throw Error(ErrorCode::DeviceNotFound, "CoreAudio device has no output");
            if (cfg_.shared)
                openShared(streams[0]);
            else
                openExclusive(streams[0]);
            if (AudioDeviceCreateIOProcID(device_, ioProc, this, &proc_) != noErr)
                throw Error(ErrorCode::DriverError, "AudioDeviceCreateIOProcID failed");
            const auto physical = get<AudioStreamBasicDescription>(streams[0], address(kAudioStreamPropertyPhysicalFormat));
            const std::string name = text(device_, kAudioObjectPropertyName);
            {
                std::lock_guard lock(statusMutex_);
                status_ = {};
                status_.mode = cfg_.shared ? "CoreAudio shared" : "CoreAudio exclusive · hog";
                status_.bufferFrames = get<UInt32>(device_, address(kAudioDevicePropertyBufferFrameSize)).value_or(0);
                status_.latencyFrames = latencyOf(streams[0]);
                status_.detail = "physical " + (physical ? describe(*physical) : std::string("?")) + ", " +
                                 (cfg_.deviceId.empty() ? "system default: " : "") + name;
            }
            log::info("coreaudio: opened %s, %s", name.c_str(), status_.detail.c_str());
            listener_ = std::make_unique<Listener>(
                device_,
                std::initializer_list<AudioObjectPropertySelector>{kAudioDevicePropertyDeviceIsAlive, kAudioDevicePropertyHogMode,
                                                                   kAudioDevicePropertyNominalSampleRate},
                [this] { check(); });
            if (cfg_.shared)
                streamListener_ = std::make_unique<Listener>(
                    stream_, std::initializer_list<AudioObjectPropertySelector>{kAudioStreamPropertyVirtualFormat},
                    [this] { check(); });
        } catch (...) {
            close();
            throw;
        }
    }

    void start() override {
        if (!proc_) return;
        deviceTime_.restart();
        const OSStatus status = AudioDeviceStart(device_, proc_);
        if (status != noErr) raiseError(Error(ErrorCode::DriverError, "AudioDeviceStart failed: " + std::to_string(status)));
    }

    void pause() override {
        if (proc_) AudioDeviceStop(device_, proc_);
    }

    void close() override {
        streamListener_.reset();
        listener_.reset();
        if (proc_) {
            AudioDeviceStop(device_, proc_);
            AudioDeviceDestroyIOProcID(device_, proc_);
            proc_ = nullptr;
        }
        if (nonMixable_) {
            AudioStreamBasicDescription mixable = *nonMixable_;
            mixable.mFormatFlags &= ~kAudioFormatFlagIsNonMixable;
            set(stream_, address(kAudioStreamPropertyPhysicalFormat), mixable);
            waitFor([&] {
                const auto physical = get<AudioStreamBasicDescription>(stream_, address(kAudioStreamPropertyPhysicalFormat));
                return !physical || sameFormat(*physical, mixable);
            });
            nonMixable_.reset();
        }
        if (hogged_) {
            std::lock_guard lock(hogMutex);
            const bool wasDefault = heldDefault.givingBack(device_);
            if (hogOwner(device_) == getpid()) set(device_, address(kAudioDevicePropertyHogMode), pid_t(-1));
            if (wasDefault) {
                waitFor([&] { return systemDefault() == device_ || outputStreams(device_).empty(); }, 100);
                heldDefault.returned();
            }
            hogged_ = false;
            giveFormatBackUnlessReopened(opening_);
        }
    }

    OutputStatus status() const override {
        std::lock_guard lock(statusMutex_);
        OutputStatus status = status_;
        status.lateCallbacks = deviceTime_.gaps();
        status.longestGapMs = deviceTime_.longestGapMs();
        if (fmt_.sampleRate) status.periodMs = double(status.bufferFrames) * 1000.0 / fmt_.sampleRate;
        return status;
    }

private:
    uint32_t latencyOf(AudioStreamID stream) const {
        UInt32 frames = get<UInt32>(stream, address(kAudioStreamPropertyLatency)).value_or(0);
        for (const auto selector : {kAudioDevicePropertyLatency, kAudioDevicePropertySafetyOffset})
            frames += get<UInt32>(device_, address(selector, kAudioObjectPropertyScopeOutput)).value_or(0);
        return frames;
    }

    void openShared(AudioStreamID stream) {
        if (const pid_t owner = hogOwner(device_); owner != -1)
            throw Error(ErrorCode::DeviceInUse, "CoreAudio device held exclusively by process " + std::to_string(owner));
        if (!supports(fmt_)) throw Error(ErrorCode::FormatNotSupported, "CoreAudio shared mode plays the device's own format");
        stream_ = stream;
    }

    void openExclusive(AudioStreamID stream) {
        stream_ = stream;
        {
            std::lock_guard lock(hogMutex);
            const pid_t owner = hogOwner(device_);
            if (owner != -1)
                throw Error(ErrorCode::DeviceInUse,
                            owner == getpid() ? "CoreAudio device already playing in CamelPlayer"
                                              : "CoreAudio device held exclusively by process " + std::to_string(owner));
            heldDefault.holding(device_);
            const OSStatus status = set(device_, address(kAudioDevicePropertyHogMode), getpid());
            if (hogOwner(device_) != getpid()) {
                if (heldDefault.givingBack(device_)) heldDefault.returned();
                throw Error(ErrorCode::DeviceInUse, "CoreAudio hog mode refused: " + std::to_string(status));
            }
            hogged_ = true;
            if (exclusiveFormat(stream, fmt_)) opening_ = borrowFormat(device_, stream, fmt_.sampleRate);
        }
        const auto target = exclusiveFormat(stream, fmt_);
        if (!target) throw Error(ErrorCode::FormatNotSupported, "CoreAudio device does not take " + audio::describe(fmt_));
        const auto selector =
            fmt_.type == SampleType::Float32 ? kAudioStreamPropertyVirtualFormat : kAudioStreamPropertyPhysicalFormat;
        if (target->mFormatFlags & kAudioFormatFlagIsNonMixable) nonMixable_ = target;
        const auto ready = [&] {
            const auto virt = get<AudioStreamBasicDescription>(stream, address(kAudioStreamPropertyVirtualFormat));
            return virt && sameFormat(*virt, *target) &&
                   get<Float64>(device_, address(kAudioDevicePropertyNominalSampleRate)) == target->mSampleRate;
        };
        for (int attempt = 0; attempt < 3 && !ready(); ++attempt) {
            set(stream, address(selector), *target);
            waitFor(ready);
        }
        if (!ready()) throw Error(ErrorCode::FormatNotSupported, "CoreAudio device did not take " + describe(*target));
    }

    void check() {
        if (raised_) return;
        if (!get<UInt32>(device_, address(kAudioDevicePropertyDeviceIsAlive)).value_or(0)) {
            if (!raised_.exchange(true)) raiseError(Error(ErrorCode::DeviceLost, "CoreAudio device disconnected"));
        } else if (const pid_t owner = hogOwner(device_); cfg_.shared ? owner != -1 : owner != getpid()) {
            if (!raised_.exchange(true))
                raiseError(
                    Error(ErrorCode::DeviceInUse, "CoreAudio device taken exclusively by process " + std::to_string(owner)));
        } else if (get<Float64>(device_, address(kAudioDevicePropertyNominalSampleRate)).value_or(0) != fmt_.sampleRate ||
                   (cfg_.shared && otherChannels())) {
            if (!raised_.exchange(true)) raiseRestart();
        }
    }

    bool otherChannels() const {
        const auto format = get<AudioStreamBasicDescription>(stream_, address(kAudioStreamPropertyVirtualFormat));
        return format && format->mChannelsPerFrame != fmt_.channels;
    }

    static OSStatus ioProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*,
                           AudioBufferList* out, const AudioTimeStamp* playedAt, void* context) {
        auto* self = static_cast<CoreAudioOutput*>(context);
        if (!out || !out->mNumberBuffers) return noErr;
        AudioBuffer& buffer = out->mBuffers[0];
        const size_t bytesPerFrame = self->fmt_.bytesPerFrame(), frames = buffer.mDataByteSize / bytesPerFrame;
        const bool timed = playedAt && (playedAt->mFlags & kAudioTimeStampSampleTimeValid);
        const bool runsOn = !timed || self->deviceTime_.tookAsItsTimeRunsOn(playedAt->mSampleTime, frames, self->fmt_.sampleRate);
        auto* data = static_cast<uint8_t*>(buffer.mData);
        if (buffer.mNumberChannels != self->fmt_.channels || !runsOn) {
            memset(data, 0, buffer.mDataByteSize);
            return noErr;
        }
        const size_t got = self->source_->render(data, frames);
        if (got < frames && !self->source_->writesSilence())
            memset(data + got * bytesPerFrame, 0, (frames - got) * bytesPerFrame);
        return noErr;
    }

    CoreAudioSettings cfg_;
    DeviceFormat fmt_;
    IRenderSource* source_ = nullptr;
    AudioObjectID device_ = kAudioObjectUnknown;
    AudioStreamID stream_ = kAudioObjectUnknown;
    AudioDeviceIOProcID proc_ = nullptr;
    bool hogged_ = false;
    uint64_t opening_ = 0;
    std::optional<AudioStreamBasicDescription> nonMixable_;
    std::atomic<bool> raised_{false};
    DeviceTime deviceTime_;
    std::unique_ptr<Listener> listener_, streamListener_;
    mutable std::mutex statusMutex_;
    OutputStatus status_;
};

constexpr auto kMainVolume = kAudioHardwareServiceDeviceProperty_VirtualMainVolume;

AudioObjectPropertyAddress ofOutput(AudioObjectPropertySelector selector) {
    return address(selector, kAudioObjectPropertyScopeOutput);
}

class CoreAudioVolume final : public OwnVolume {
public:
    explicit CoreAudioVolume(AudioObjectID device)
        : device_(device), writes_(dispatch_queue_create("camel.coreaudio.volume", DISPATCH_QUEUE_SERIAL)),
          listener_(
              device, {kMainVolume, kAudioDevicePropertyVolumeScalar, kAudioDevicePropertyMute}, [this] { read(); },
              kAudioObjectPropertyScopeOutput) {
        read();
    }
    ~CoreAudioVolume() override {
        dispatch_sync(writes_, ^{
                      });
        dispatch_release(writes_);
    }
    CoreAudioVolume(const CoreAudioVolume&) = delete;
    CoreAudioVolume& operator=(const CoreAudioVolume&) = delete;

    std::optional<PlayerLevel> current() const override {
        std::lock_guard lock(mutex_);
        return level_;
    }
    void setLevel(uint32_t level) override { write(kMainVolume, Float32(std::min(level, 100u)) / 100.0f); }
    void setMuted(bool muted) override { write(kAudioDevicePropertyMute, UInt32(muted)); }

private:
    template <class T> void write(AudioObjectPropertySelector selector, T value) {
        const AudioObjectID device = device_;
        dispatch_async(writes_, ^{
          set(device, ofOutput(selector), value);
        });
    }

    void read() {
        std::lock_guard lock(mutex_);
        level_.reset();
        const auto scalar = get<Float32>(device_, ofOutput(kMainVolume));
        if (!scalar) return;
        const auto db = get<Float32>(device_, ofOutput(kAudioDevicePropertyVolumeDecibels));
        level_ = PlayerLevel{uint32_t(std::lround(std::clamp(*scalar, 0.0f, 1.0f) * 100)),
                             get<UInt32>(device_, ofOutput(kAudioDevicePropertyMute)).value_or(0) != 0,
                             db ? std::optional<double>(*db) : std::nullopt};
    }

    AudioObjectID device_;
    mutable std::mutex mutex_;
    std::optional<PlayerLevel> level_;
    dispatch_queue_t writes_;
    Listener listener_;
};

} // namespace

std::unique_ptr<OwnVolume> openCoreAudioVolume(const std::string& deviceId) try {
    const AudioObjectID device = findDevice(deviceId);
    const auto volume = ofOutput(kMainVolume);
    Boolean settable = false;
    if (!AudioObjectHasProperty(device, &volume) || AudioObjectIsPropertySettable(device, &volume, &settable) != noErr ||
        !settable)
        return nullptr;
    return std::make_unique<CoreAudioVolume>(device);
} catch (const Error&) {
    return nullptr;
}

std::unique_ptr<IOutput> createCoreAudioOutput(const CoreAudioSettings& s) {
    return std::make_unique<CoreAudioOutput>(s);
}

std::vector<DeviceEntry> listCoreAudioDevices() {
    std::vector<DeviceEntry> out;
    for (const AudioObjectID d : outputDevices()) {
        const std::string uid = text(d, kAudioDevicePropertyDeviceUID);
        out.push_back({uid, text(d, kAudioObjectPropertyName), uid});
    }
    return out;
}

std::string defaultCoreAudioDevice() {
    const AudioObjectID d = defaultDevice();
    return d == kAudioObjectUnknown ? std::string() : text(d, kAudioDevicePropertyDeviceUID);
}

std::unique_ptr<DeviceWatcher> watchDefaultRenderDevice(std::function<void()> onDefaultChanged) {
    return std::make_unique<Listener>(kAudioObjectSystemObject,
                                      std::initializer_list<AudioObjectPropertySelector>{
                                          kAudioHardwarePropertyDefaultOutputDevice, kAudioHardwarePropertyDevices},
                                      [last = defaultDevice(), changed = std::move(onDefaultChanged)]() mutable {
                                          if (const AudioObjectID now = defaultDevice(); now != last) {
                                              last = now;
                                              changed();
                                          }
                                      });
}

std::unique_ptr<DeviceWatcher> watchAudioDevices(std::function<void()> onChange) {
    return std::make_unique<Listener>(kAudioObjectSystemObject,
                                      std::initializer_list<AudioObjectPropertySelector>{kAudioHardwarePropertyDevices},
                                      std::move(onChange));
}

} // namespace camel::audio
