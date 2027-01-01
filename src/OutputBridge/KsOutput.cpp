// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "OutputBridge/KsOutput.h"

#include "OutputBridge/WaveFormat.h" // windows + ks headers first

#include <avrt.h>
#include <setupapi.h>

#include <atomic>
#include <charconv>
#include <future>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

#include "Common/platform/win/WideText.h"
#include "Common/util/Log.h"
#include "OutputBridge/GuidText.h"
#include "OutputBridge/LostTime.h"
#include "OutputBridge/Mmcss.h"
#include "OutputBridge/OutputChoices.h"
#include "OutputBridge/PaceCheck.h"

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "avrt.lib")

namespace camel::audio {
namespace {

// Not in the user-mode SDK headers (WDK only).
const GUID kRtAudioSet = {0xa855a48c, 0x2f78, 0x4729, {0x90, 0x51, 0x19, 0x68, 0x74, 0x6b, 0x9e, 0xef}};

using KsCreatePinFn = DWORD(WINAPI*)(HANDLE, PKSPIN_CONNECT, ACCESS_MASK, PHANDLE);

KsCreatePinFn ksCreatePinFn() {
    static KsCreatePinFn fn = [] {
        HMODULE m = LoadLibraryW(L"ksuser.dll");
        return m ? reinterpret_cast<KsCreatePinFn>(GetProcAddress(m, "KsCreatePin")) : nullptr;
    }();
    return fn;
}

// One event a thread, reset for each request: the render thread may ask for the position every few milliseconds.
struct ThreadEvent {
    HANDLE handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ThreadEvent() = default;
    ThreadEvent(const ThreadEvent&) = delete;
    ThreadEvent& operator=(const ThreadEvent&) = delete;
    ~ThreadEvent() {
        if (handle) CloseHandle(handle);
    }
};

bool ksIoctl(HANDLE h, DWORD code, void* in, DWORD inSize, void* out, DWORD outSize, DWORD* ret = nullptr) {
    thread_local const ThreadEvent event;
    OVERLAPPED ov{};
    ov.hEvent = event.handle;
    if (ov.hEvent) ResetEvent(ov.hEvent);
    DWORD got = 0;
    BOOL ok = DeviceIoControl(h, code, in, inSize, out, outSize, &got, &ov);
    if (!ok && GetLastError() == ERROR_IO_PENDING) ok = GetOverlappedResult(h, &ov, &got, TRUE);
    DWORD e = ok ? 0 : GetLastError();
    if (ret) *ret = got;
    SetLastError(e);
    return ok != FALSE;
}

KSPROPERTY ksProp(const GUID& set, ULONG id, ULONG flags) {
    KSPROPERTY p{};
    p.Set = set;
    p.Id = id;
    p.Flags = flags;
    return p;
}

std::vector<BYTE> pinPropVar(HANDLE f, ULONG pin, ULONG id) {
    KSP_PIN p{};
    p.Property = ksProp(KSPROPSETID_Pin, id, KSPROPERTY_TYPE_GET);
    p.PinId = pin;
    DWORD need = 0;
    ksIoctl(f, IOCTL_KS_PROPERTY, &p, sizeof p, nullptr, 0, &need);
    if (!need) return {};
    std::vector<BYTE> b(need);
    if (!ksIoctl(f, IOCTL_KS_PROPERTY, &p, sizeof p, b.data(), need, &need)) return {};
    b.resize(need);
    return b;
}

template <class T> bool pinProp(HANDLE f, ULONG pin, ULONG id, T& out) {
    KSP_PIN p{};
    p.Property = ksProp(KSPROPSETID_Pin, id, KSPROPERTY_TYPE_GET);
    p.PinId = pin;
    return ksIoctl(f, IOCTL_KS_PROPERTY, &p, sizeof p, &out, sizeof out);
}

// DEVPKEY_Device_ContainerId, which devpkey.h defines only where INITGUID is.
constexpr DEVPROPKEY kContainerId = {{0x8c7ed206, 0x3f8a, 0x4827, {0xb3, 0xab, 0xae, 0x9e, 0x1f, 0xae, 0xfc, 0x6c}}, 2};

struct Filter {
    std::wstring path;
    std::string name;
    bool realtime = false;
    std::string container;
};

std::string regString(HKEY k, const wchar_t* value) {
    wchar_t buf[512];
    DWORD sz = sizeof buf, type = 0;
    if (RegQueryValueExW(k, value, nullptr, &type, reinterpret_cast<BYTE*>(buf), &sz) != ERROR_SUCCESS || type != REG_SZ)
        return {};
    buf[511] = 0;
    return toUtf8(buf);
}

std::vector<Filter> renderFilters() {
    std::vector<Filter> out;
    HDEVINFO di = SetupDiGetClassDevsW(&KSCATEGORY_RENDER, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (di == INVALID_HANDLE_VALUE) return out;
    for (DWORD i = 0;; i++) {
        SP_DEVICE_INTERFACE_DATA ifd{sizeof ifd};
        if (!SetupDiEnumDeviceInterfaces(di, nullptr, &KSCATEGORY_RENDER, i, &ifd)) break;
        SP_DEVICE_INTERFACE_DATA alias{sizeof alias};
        if (!SetupDiGetDeviceInterfaceAlias(di, &ifd, &KSCATEGORY_AUDIO, &alias)) continue;
        SP_DEVICE_INTERFACE_DATA rt{sizeof rt};
        bool realtime = SetupDiGetDeviceInterfaceAlias(di, &ifd, &KSCATEGORY_REALTIME, &rt) != FALSE;
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(di, &ifd, nullptr, 0, &need, nullptr);
        std::vector<BYTE> b(need);
        auto det = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(b.data());
        det->cbSize = sizeof(*det);
        SP_DEVINFO_DATA dev{sizeof dev};
        if (!SetupDiGetDeviceInterfaceDetailW(di, &ifd, det, need, nullptr, &dev)) continue;
        std::string ifName;
        HKEY k = SetupDiOpenDeviceInterfaceRegKey(di, &ifd, 0, KEY_READ);
        if (k != INVALID_HANDLE_VALUE) {
            ifName = regString(k, L"FriendlyName");
            RegCloseKey(k);
        }
        wchar_t devName[512] = L"";
        if (!SetupDiGetDeviceRegistryPropertyW(di, &dev, SPDRP_FRIENDLYNAME, nullptr, reinterpret_cast<BYTE*>(devName),
                                               sizeof devName, nullptr))
            SetupDiGetDeviceRegistryPropertyW(di, &dev, SPDRP_DEVICEDESC, nullptr, reinterpret_cast<BYTE*>(devName),
                                              sizeof devName, nullptr);
        std::string name = toUtf8(devName);
        if (!ifName.empty()) name += " / " + ifName;
        GUID container{};
        DEVPROPTYPE type = 0;
        const bool known = SetupDiGetDevicePropertyW(di, &dev, &kContainerId, &type, reinterpret_cast<BYTE*>(&container),
                                                     sizeof container, nullptr, 0) &&
                           type == DEVPROP_TYPE_GUID;
        out.push_back({det->DevicePath, name, realtime, known ? guidText(container) : std::string()});
    }
    SetupDiDestroyDeviceInfoList(di);
    return out;
}

HANDLE openFilter(const std::wstring& path) {
    return CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
}

// Why openFilter failed: an interface path that no longer exists is an unplugged device.
Error filterError() {
    const DWORD e = GetLastError();
    if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND || e == ERROR_DEVICE_NOT_CONNECTED || e == ERROR_DEV_NOT_EXIST ||
        e == ERROR_NO_SUCH_DEVICE)
        return Error(ErrorCode::DeviceNotFound, "KS device not connected");
    char msg[64];
    const int length = snprintf(msg, sizeof msg, "KS filter cannot be opened: %lu", e);
    return Error(ErrorCode::DeviceInUse, length > 0 && size_t(length) < sizeof msg ? msg : "KS filter cannot be opened");
}

constexpr double kDefaultBufferMs = 20.0; // KsSettings::bufferMs default

struct PinInfo {
    bool pcmRender = false, standard = false, looped = false;
    std::string name;
    struct Range {
        bool isFloat;
        ULONG minBits, maxBits, minRate, maxRate;
    };
    std::vector<Range> ranges;
    // Audio data ranges that are neither PCM nor float. Windows defines no KS DSD subtype, so a vendor DSD format
    // would appear here. It is only reported; KS plays DSD as DoP or PCM (docs/Plan.md §5.7, §5.8).
    std::vector<GUID> otherAudioFormats;
};

PinInfo pinInfo(HANDLE f, ULONG pin) {
    PinInfo pi;
    KSPIN_DATAFLOW flow = KSPIN_DATAFLOW_IN;
    KSPIN_COMMUNICATION comm{};
    if (!pinProp(f, pin, KSPROPERTY_PIN_DATAFLOW, flow) || !pinProp(f, pin, KSPROPERTY_PIN_COMMUNICATION, comm)) return pi;
    if (flow != KSPIN_DATAFLOW_IN || (comm != KSPIN_COMMUNICATION_SINK && comm != KSPIN_COMMUNICATION_BOTH)) return pi;
    auto nm = pinPropVar(f, pin, KSPROPERTY_PIN_NAME);
    if (!nm.empty()) {
        nm.push_back(0);
        nm.push_back(0);
        pi.name = toUtf8(reinterpret_cast<const wchar_t*>(nm.data()));
    }
    auto itf = pinPropVar(f, pin, KSPROPERTY_PIN_INTERFACES);
    if (itf.size() >= sizeof(KSMULTIPLE_ITEM)) {
        auto mi = reinterpret_cast<KSMULTIPLE_ITEM*>(itf.data());
        auto ids = reinterpret_cast<KSIDENTIFIER*>(mi + 1);
        for (ULONG i = 0; i < mi->Count && reinterpret_cast<BYTE*>(ids + i + 1) <= itf.data() + itf.size(); i++) {
            if (ids[i].Set != KSINTERFACESETID_Standard) continue;
            if (ids[i].Id == KSINTERFACE_STANDARD_STREAMING) pi.standard = true;
            if (ids[i].Id == KSINTERFACE_STANDARD_LOOPED_STREAMING) pi.looped = true;
        }
    }
    auto dr = pinPropVar(f, pin, KSPROPERTY_PIN_DATARANGES);
    if (dr.size() < sizeof(KSMULTIPLE_ITEM)) return pi;
    auto mi = reinterpret_cast<KSMULTIPLE_ITEM*>(dr.data());
    BYTE* p = reinterpret_cast<BYTE*>(mi + 1);
    BYTE* end = dr.data() + dr.size();
    bool attrNext = false;
    for (ULONG i = 0; i < mi->Count && p + sizeof(KSDATARANGE) <= end; i++) {
        auto r = reinterpret_cast<KSDATARANGE*>(p);
        ULONG sz = r->FormatSize;
        if (!sz) break;
        if (attrNext) { // attribute list following a range with KSDATARANGE_ATTRIBUTES
            attrNext = false;
            p += (sz + 7) & ~7u;
            continue;
        }
        bool audio = r->MajorFormat == KSDATAFORMAT_TYPE_AUDIO || r->MajorFormat == KSDATAFORMAT_TYPE_WILDCARD;
        bool isFloat = r->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
        bool pcm = r->SubFormat == KSDATAFORMAT_SUBTYPE_PCM || isFloat || r->SubFormat == KSDATAFORMAT_SUBTYPE_WILDCARD;
        bool wfx = r->Specifier == KSDATAFORMAT_SPECIFIER_WAVEFORMATEX || r->Specifier == KSDATAFORMAT_SPECIFIER_WILDCARD;
        if (audio && pcm && wfx && sz >= sizeof(KSDATARANGE_AUDIO)) {
            auto a = reinterpret_cast<KSDATARANGE_AUDIO*>(r);
            pi.ranges.push_back({isFloat, a->MinimumBitsPerSample, a->MaximumBitsPerSample, a->MinimumSampleFrequency,
                                 a->MaximumSampleFrequency});
            pi.pcmRender = true;
        } else if (r->MajorFormat == KSDATAFORMAT_TYPE_AUDIO && !pcm) {
            pi.otherAudioFormats.push_back(r->SubFormat);
        }
        if (r->Flags & KSDATARANGE_ATTRIBUTES) attrNext = true;
        p += (sz + 7) & ~7u;
    }
    return pi;
}

DWORD createPin(HANDLE filter, ULONG pinId, bool looped, const DeviceFormat& fmt, HANDLE* pin) {
    BYTE buf[sizeof(KSPIN_CONNECT) + sizeof(KSDATAFORMAT_WAVEFORMATEXTENSIBLE)] = {};
    auto c = reinterpret_cast<KSPIN_CONNECT*>(buf);
    c->Interface.Set = KSINTERFACESETID_Standard;
    c->Interface.Id = looped ? KSINTERFACE_STANDARD_LOOPED_STREAMING : KSINTERFACE_STANDARD_STREAMING;
    c->Medium.Set = KSMEDIUMSETID_Standard;
    c->Medium.Id = KSMEDIUM_TYPE_ANYINSTANCE;
    c->PinId = pinId;
    c->Priority.PriorityClass = KSPRIORITY_NORMAL;
    c->Priority.PrioritySubClass = 1;
    auto f = reinterpret_cast<KSDATAFORMAT_WAVEFORMATEXTENSIBLE*>(c + 1);
    WAVEFORMATEXTENSIBLE wf = makeWaveFormat(fmt);
    f->DataFormat.FormatSize = sizeof(*f);
    f->DataFormat.SampleSize = wf.Format.nBlockAlign;
    f->DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
    f->DataFormat.SubFormat = wf.SubFormat;
    f->DataFormat.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
    f->WaveFormatExt = wf;
    *pin = nullptr;
    KsCreatePinFn fn = ksCreatePinFn();
    return fn ? fn(filter, c, GENERIC_READ | GENERIC_WRITE, pin) : ERROR_PROC_NOT_FOUND;
}

// Pins held by another client fail with driver-specific codes (§15.5); report only those as suspected contention.
ErrorCode pinErrorCode(DWORD e) {
    switch (e) {
    case ERROR_NO_MATCH:
        return ErrorCode::FormatNotSupported;
    case ERROR_INVALID_FUNCTION:
    case ERROR_BAD_COMMAND:
    case ERROR_BUSY:
    case ERROR_SHARING_VIOLATION:
        return ErrorCode::DeviceInUse;
    case ERROR_FILE_NOT_FOUND:
    case ERROR_DEV_NOT_EXIST:
    case ERROR_DEVICE_NOT_CONNECTED:
    case ERROR_NO_SUCH_DEVICE:
    case ERROR_DEVICE_REMOVED:
        return ErrorCode::DeviceLost;
    default:
        return ErrorCode::DriverError;
    }
}

bool setState(HANDLE pin, KSSTATE s) {
    KSPROPERTY p = ksProp(KSPROPSETID_Connection, KSPROPERTY_CONNECTION_STATE, KSPROPERTY_TYPE_SET);
    return ksIoctl(pin, IOCTL_KS_PROPERTY, &p, sizeof p, &s, sizeof s);
}

bool parseDeviceId(const std::string& id, std::wstring& path, ULONG& pin) {
    auto bar = id.rfind('|');
    if (bar == std::string::npos || !bar || bar + 1 == id.size()) return false;
    const auto [end, error] = std::from_chars(id.data() + bar + 1, id.data() + id.size(), pin);
    if (error != std::errc{} || end != id.data() + id.size()) return false;
    path = toWide(id.substr(0, bar));
    return true;
}

enum class Mode : uint8_t { RtEvent, RtPoll, Standard };

class KsOutput final : public IOutput {
public:
    explicit KsOutput(KsSettings s) : cfg_(std::move(s)) {
        if (!parseDeviceId(cfg_.deviceId, path_, pinId_)) { // default: first PCM render pin
            if (!cfg_.deviceId.empty()) throw Error(ErrorCode::DeviceNotFound, "invalid KS device id");
            auto pins = listKsPins();
            if (!pins.empty()) parseDeviceId(pins.front().id, path_, pinId_);
        }
        for (auto& f : renderFilters())
            if (_wcsicmp(f.path.c_str(), path_.c_str()) == 0) realtimeFilter_ = f.realtime;
        wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!wake_) throw Error(ErrorCode::DriverError, "cannot create KS wake event");
    }
    ~KsOutput() override {
        close();
        CloseHandle(wake_);
    }

    bool supports(const DeviceFormat& f) override {
        if (f.type == SampleType::Dsd8) return false;
        std::lock_guard lock(capsMutex_);
        auto key = std::make_tuple(f.sampleRate, f.channels, int(f.type));
        if (auto it = caps_.find(key); it != caps_.end()) return it->second;
        if (path_.empty()) throw Error(ErrorCode::DeviceNotFound, "no KS render pin available");
        HANDLE filter = openFilter(path_);
        if (filter == INVALID_HANDLE_VALUE) throw filterError();
        PinInfo pi = pinInfo(filter, pinId_);
        bool ok = false;
        bool definite = true;
        if (pi.pcmRender) {
            HANDLE pin = nullptr;
            DWORD e = createPin(filter, pinId_, useLooped(pi), f, &pin);
            if (e == ERROR_SUCCESS && pin) {
                ok = true;
                CloseHandle(pin);
            } else if (e != ERROR_NO_MATCH) {
                // Busy pins fail with driver-specific codes (§15.5). Answer from the data ranges so that
                // open() runs and reports "in use" instead of the track being skipped as unsupported.
                definite = false;
                const ULONG bits = bytesPerSample(f.type) * 8;
                for (auto& r : pi.ranges)
                    if (r.isFloat == (f.type == SampleType::Float32) && bits >= r.minBits && bits <= r.maxBits &&
                        f.sampleRate >= r.minRate && f.sampleRate <= r.maxRate)
                        ok = true;
            }
        }
        CloseHandle(filter);
        if (definite) caps_[key] = ok;
        return ok;
    }

    void open(const DeviceFormat& f, IRenderSource* source) override {
        close();
        if (f.type == SampleType::Dsd8) throw Error(ErrorCode::FormatNotSupported, "native DSD is not available on KS");
        fmt_ = f;
        source_ = source;
        quit_ = false;
        running_ = false;
        ResetEvent(wake_);
        std::promise<void> opened;
        auto result = opened.get_future();
        thread_ = std::thread([this, p = std::move(opened)]() mutable { threadMain(p); });
        try {
            result.get();
        } catch (...) {
            thread_.join();
            throw;
        }
    }

    void start() override { command(true); }
    void pause() override { command(false); }

    void close() override {
        if (!thread_.joinable()) return;
        quit_ = true;
        SetEvent(wake_);
        thread_.join();
    }

    OutputStatus status() const override {
        std::lock_guard lock(statusMutex_);
        OutputStatus status = status_;
        lost_.report(status);
        return status;
    }

private:
    bool useLooped(const PinInfo& pi) const {
        switch (cfg_.mode) {
        case KsMode::WaveRtEvent:
        case KsMode::WaveRtPoll:
            return true;
        case KsMode::Standard:
            return false;
        case KsMode::Auto:
            return pi.looped && realtimeFilter_;
        }
        return false;
    }

    void command(bool run) {
        if (!thread_.joinable()) return;
        std::unique_lock lock(cmdMutex_);
        running_ = run;
        SetEvent(wake_);
        cmdCv_.wait_for(lock, std::chrono::seconds(3), [&] { return applied_ == run || threadDone_; });
    }

    void notifyApplied(bool state) {
        std::lock_guard lock(cmdMutex_);
        applied_ = state;
        cmdCv_.notify_all();
    }

    void setStatus(const char* mode, uint32_t frames, const std::string& detail, std::vector<std::string> adjustments = {}) {
        std::lock_guard lock(statusMutex_);
        status_.adjustments = std::move(adjustments);
        if (!mmcssAdjustment_.empty()) status_.adjustments.push_back(mmcssAdjustment_);
        status_.mode = mode;
        status_.bufferFrames = frames;
        status_.detail = detail + ", " + nativeDsdNote_;
    }

    void threadMain(std::promise<void>& opened);
    void runWaveRt(HANDLE pin, bool notify, std::promise<void>& opened);
    void runStandard(HANDLE pin, std::promise<void>& opened);
    bool waitRunning(); // blocks while paused; false when quitting
    void finish(DWORD err, const char* what);
    void tooFast();

    KsSettings cfg_;
    std::wstring path_;
    ULONG pinId_ = 0;
    bool realtimeFilter_ = false;
    DeviceFormat fmt_;
    IRenderSource* source_ = nullptr;
    std::thread thread_;
    std::atomic<bool> quit_{false}, running_{false};
    HANDLE wake_ = nullptr;
    std::mutex cmdMutex_;
    std::condition_variable cmdCv_;
    bool applied_ = false, threadDone_ = false;
    mutable std::mutex statusMutex_;
    OutputStatus status_;
    LostTime lost_;
    std::string nativeDsdNote_;   // KS thread, before setStatus
    std::string mmcssAdjustment_; // KS thread, before setStatus
    std::mutex capsMutex_;
    std::map<std::tuple<uint32_t, uint32_t, int>, bool> caps_;
};

void KsOutput::threadMain(std::promise<void>& opened) {
    {
        std::lock_guard lock(cmdMutex_);
        applied_ = false;
        threadDone_ = false;
    }
    HANDLE filter = path_.empty() ? INVALID_HANDLE_VALUE : openFilter(path_);
    if (filter == INVALID_HANDLE_VALUE) {
        opened.set_exception(std::make_exception_ptr(
            path_.empty() ? Error(ErrorCode::DeviceNotFound, "no KS render pin available") : filterError()));
        return;
    }
    PinInfo pi = pinInfo(filter, pinId_);
    nativeDsdNote_ = "native DSD: not available on KS";
    const char* separator = "; pin also lists non-PCM formats ";
    for (const GUID& g : pi.otherAudioFormats) {
        char text[40];
        const int length =
            snprintf(text, sizeof text, "%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X", g.Data1, g.Data2, g.Data3,
                     g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
        if (length <= 0 || size_t(length) >= sizeof text) continue;
        nativeDsdNote_ += separator + std::string(text);
        separator = ", ";
    }
    const bool looped = useLooped(pi);
    HANDLE pin = nullptr;
    DWORD e = createPin(filter, pinId_, looped, fmt_, &pin);
    CloseHandle(filter);
    if (e != ERROR_SUCCESS || !pin) {
        char msg[96];
        const int length = snprintf(msg, sizeof msg, "KsCreatePin failed: %lu", e);
        if (length < 0 || size_t(length) >= sizeof msg) strcpy_s(msg, "KsCreatePin failed");
        opened.set_exception(std::make_exception_ptr(Error(pinErrorCode(e), msg)));
        return;
    }
    timeBeginPeriod(1);
    {
        const MmcssScope mmcss(cfg_.mmcssTask, cfg_.mmcssPriority);
        mmcssAdjustment_ = mmcss.adjustment();
        if (looped) {
            bool notify = cfg_.mode != KsMode::WaveRtPoll;
            runWaveRt(pin, notify, opened);
        } else {
            runStandard(pin, opened);
        }
        setState(pin, KSSTATE_PAUSE);
        setState(pin, KSSTATE_ACQUIRE);
        setState(pin, KSSTATE_STOP);
        CloseHandle(pin);
    }
    timeEndPeriod(1);
    std::lock_guard lock(cmdMutex_);
    threadDone_ = true;
    cmdCv_.notify_all();
}

bool KsOutput::waitRunning() {
    while (!quit_ && !running_) WaitForSingleObject(wake_, INFINITE);
    return !quit_;
}

void KsOutput::finish(DWORD err, const char* what) {
    if (!err || quit_) return;
    char msg[128];
    const int length = snprintf(msg, sizeof msg, "%s: %lu", what, err);
    if (length < 0 || size_t(length) >= sizeof msg) strcpy_s(msg, "KS output failed");
    log::error("ks: %s", msg);
    raiseError(Error(ErrorCode::DeviceLost, msg));
}

void KsOutput::tooFast() {
    if (quit_) return;
    log::warn("ks: %s", kDeviceRunsFast);
    raiseError(Error(ErrorCode::DriverError, kDeviceRunsFast));
}

void KsOutput::runWaveRt(HANDLE pin, bool notify, std::promise<void>& opened) {
    const UINT blk = fmt_.bytesPerFrame();
    KSRTAUDIO_BUFFER rb{};
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    const auto allocate = [&](double ms) {
        const DWORD want = DWORD(fmt_.sampleRate * ms / 1000.0) * blk;
        bool ok = false;
        if (notify) {
            KSRTAUDIO_BUFFER_PROPERTY_WITH_NOTIFICATION bp{};
            bp.Property = ksProp(kRtAudioSet, KSPROPERTY_RTAUDIO_BUFFER_WITH_NOTIFICATION, KSPROPERTY_TYPE_GET);
            bp.RequestedBufferSize = want;
            bp.NotificationCount = 2;
            ok = ksIoctl(pin, IOCTL_KS_PROPERTY, &bp, sizeof bp, &rb, sizeof rb);
            if (ok) {
                KSRTAUDIO_NOTIFICATION_EVENT_PROPERTY np{};
                np.Property = ksProp(kRtAudioSet, KSPROPERTY_RTAUDIO_REGISTER_NOTIFICATION_EVENT, KSPROPERTY_TYPE_GET);
                np.NotificationEvent = ev;
                ok = ksIoctl(pin, IOCTL_KS_PROPERTY, &np, sizeof np, nullptr, 0);
            }
            if (!ok && cfg_.mode == KsMode::Auto) { // driver without notification support: fall back to polling
                log::info("ks: WaveRT notification unavailable (%lu), polling instead", GetLastError());
                notify = false;
            }
        }
        if (!notify) {
            KSRTAUDIO_BUFFER_PROPERTY bp{};
            bp.Property = ksProp(kRtAudioSet, KSPROPERTY_RTAUDIO_BUFFER, KSPROPERTY_TYPE_GET);
            bp.RequestedBufferSize = want;
            ok = ksIoctl(pin, IOCTL_KS_PROPERTY, &bp, sizeof bp, &rb, sizeof rb);
        }
        return ok && rb.BufferAddress;
    };
    bool ok = allocate(cfg_.bufferMs);
    std::vector<std::string> adjustments;
    if (!ok && cfg_.bufferMs != kDefaultBufferMs) {
        ok = allocate(kDefaultBufferMs);
        char requested[32];
        const int length = snprintf(requested, sizeof requested, "%.1f ms", cfg_.bufferMs);
        if (ok && length > 0 && size_t(length) < sizeof requested)
            adjustments.push_back(requestedVsActive("KS WaveRT buffer", requested, "20.0 ms (driver refused the request)"));
    }
    if (!ok || !rb.BufferAddress) {
        char msg[96];
        const int length = snprintf(msg, sizeof msg, "KSPROPERTY_RTAUDIO_BUFFER failed: %lu", GetLastError());
        if (length < 0 || size_t(length) >= sizeof msg) strcpy_s(msg, "KSPROPERTY_RTAUDIO_BUFFER failed");
        CloseHandle(ev);
        opened.set_exception(std::make_exception_ptr(Error(ErrorCode::DriverError, msg)));
        return;
    }
    auto base = static_cast<BYTE*>(rb.BufferAddress);
    const ULONG size = rb.ActualBufferSize / blk * blk;
    volatile ULONG* posReg = nullptr;
    KSRTAUDIO_HWREGISTER_PROPERTY hp{};
    hp.Property = ksProp(kRtAudioSet, KSPROPERTY_RTAUDIO_POSITIONREGISTER, KSPROPERTY_TYPE_GET);
    KSRTAUDIO_HWREGISTER hr{};
    if (ksIoctl(pin, IOCTL_KS_PROPERTY, &hp, sizeof hp, &hr, sizeof hr) && hr.Register)
        posReg = static_cast<volatile ULONG*>(hr.Register);
    char detail[128];
    const int detailLength = snprintf(detail, sizeof detail, "buffer %lu bytes (%.2f ms), position %s", rb.ActualBufferSize,
                                      rb.ActualBufferSize * 1000.0 / (fmt_.sampleRate * blk), posReg ? "register" : "property");
    setStatus(notify ? "KS · WaveRT event" : "KS · WaveRT polling", size / blk,
              detailLength < 0 || size_t(detailLength) >= sizeof detail ? "buffer status unavailable" : detail,
              std::move(adjustments));
    const double bufferMs = size * 1000.0 / (fmt_.sampleRate * blk);
    const DWORD sleepMs = std::max<DWORD>(1, DWORD(bufferMs / 4));
    lost_.reset(fmt_.sampleRate, notify ? bufferMs / 2 : double(sleepMs));
    opened.set_value();

    auto readPos = [&](ULONG& out) -> bool {
        if (posReg) {
            out = *posReg % size;
            return true;
        }
        KSPROPERTY ap = ksProp(KSPROPSETID_Audio, KSPROPERTY_AUDIO_POSITION, KSPROPERTY_TYPE_GET);
        KSAUDIO_POSITION apos{};
        if (!ksIoctl(pin, IOCTL_KS_PROPERTY, &ap, sizeof ap, &apos, sizeof apos)) return false;
        out = ULONG(apos.PlayOffset % size);
        return true;
    };
    PaceCheck pace(fmt_.sampleRate, uint64_t(size / blk));
    auto fill = [&](ULONG from, ULONG to) { // circular [from, to)
        ULONG n = (to + size - from) % size;
        for (ULONG done = 0; done < n;) {
            ULONG at = (from + done) % size, chunk = std::min(n - done, size - at);
            size_t got = source_->render(base + at, chunk / blk);
            if (got * blk < chunk) memset(base + at + got * blk, 0, chunk - got * blk);
            done += chunk;
        }
        if (rb.CallMemoryBarrier) MemoryBarrier();
        const auto now = PaceCheck::Clock::now();
        pace.took(n / blk, now);
        lost_.took(n / blk, now);
    };

    DWORD err = 0;
    bool runningState = false;
    ULONG wr = 0;
    while (!quit_ && !pace.fast()) {
        if (!running_) {
            if (runningState) {
                setState(pin, KSSTATE_PAUSE);
                runningState = false;
            }
            notifyApplied(false);
            if (!waitRunning()) break;
            continue;
        }
        if (!runningState) {
            // (Re)start: fill everything except one frame, then run from the start of the buffer.
            setState(pin, KSSTATE_STOP);
            pace.restart(PaceCheck::Clock::now());
            lost_.restart();
            fill(0, size - blk);
            wr = size - blk;
            setState(pin, KSSTATE_ACQUIRE);
            setState(pin, KSSTATE_PAUSE);
            if (!setState(pin, KSSTATE_RUN)) {
                err = GetLastError();
                break;
            }
            runningState = true;
            notifyApplied(true);
        }
        if (notify) {
            HANDLE hs[2] = {ev, wake_};
            DWORD w = WaitForMultipleObjects(2, hs, FALSE, 2000);
            if (w == WAIT_TIMEOUT) {
                err = ERROR_TIMEOUT;
                break;
            }
            if (w == WAIT_OBJECT_0 + 1) continue;
        } else {
            WaitForSingleObject(wake_, sleepMs);
        }
        ULONG pos = 0;
        if (!readPos(pos)) {
            err = GetLastError();
            break;
        }
        pos = pos / blk * blk;
        ULONG target = (pos + size - blk) % size; // keep the writer one frame behind the play cursor
        fill(wr, target);
        wr = target;
    }
    if (notify) {
        KSRTAUDIO_NOTIFICATION_EVENT_PROPERTY np{};
        np.Property = ksProp(kRtAudioSet, KSPROPERTY_RTAUDIO_UNREGISTER_NOTIFICATION_EVENT, KSPROPERTY_TYPE_GET);
        np.NotificationEvent = ev;
        ksIoctl(pin, IOCTL_KS_PROPERTY, &np, sizeof np, nullptr, 0);
    }
    CloseHandle(ev);
    if (pace.fast()) tooFast();
    finish(err, "WaveRT stream");
}

void KsOutput::runStandard(HANDLE pin, std::promise<void>& opened) {
    const int n = std::clamp(cfg_.packetCount, 2, 16);
    const UINT blk = fmt_.bytesPerFrame();
    const DWORD pktFrames = std::max<DWORD>(64, DWORD(fmt_.sampleRate * cfg_.packetMs / 1000.0));
    const DWORD pktBytes = pktFrames * blk;
    std::vector<std::vector<BYTE>> bufs(n, std::vector<BYTE>(pktBytes));
    std::vector<KSSTREAM_HEADER> hdr(n);
    std::vector<OVERLAPPED> ov(n);
    for (auto& o : ov) {
        o = {};
        o.hEvent = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    }
    char detail[96];
    const int detailLength =
        snprintf(detail, sizeof detail, "%d packets × %lu frames (%.1f ms)", n, pktFrames, pktFrames * 1000.0 / fmt_.sampleRate);
    setStatus("KS · standard streaming", pktFrames * n,
              detailLength < 0 || size_t(detailLength) >= sizeof detail ? "streaming buffer status unavailable" : detail);
    lost_.reset(fmt_.sampleRate, pktFrames * 1000.0 / fmt_.sampleRate);
    opened.set_value();

    PaceCheck pace(fmt_.sampleRate, uint64_t(pktFrames) * n);
    auto submit = [&](int i) -> bool {
        pace.took(pktFrames, PaceCheck::Clock::now());
        size_t got = source_->render(bufs[i].data(), pktFrames);
        if (got < pktFrames) memset(bufs[i].data() + got * blk, 0, (pktFrames - got) * blk);
        hdr[i] = {};
        hdr[i].Size = sizeof(KSSTREAM_HEADER);
        hdr[i].PresentationTime.Numerator = 1;
        hdr[i].PresentationTime.Denominator = 1;
        hdr[i].FrameExtent = pktBytes;
        hdr[i].DataUsed = pktBytes;
        hdr[i].Data = bufs[i].data();
        ResetEvent(ov[i].hEvent);
        if (DeviceIoControl(pin, IOCTL_KS_WRITE_STREAM, nullptr, 0, &hdr[i], sizeof hdr[i], nullptr, &ov[i]) ||
            GetLastError() == ERROR_IO_PENDING) {
            lost_.took(pktFrames, LostTime::Clock::now());
            return true;
        }
        const DWORD error = GetLastError();
        SetEvent(ov[i].hEvent); // nothing is pending on it
        SetLastError(error);
        return false;
    };
    // STOP cancels queued packets; each one is done before its buffer, header and OVERLAPPED go.
    auto drain = [&] {
        setState(pin, KSSTATE_PAUSE);
        setState(pin, KSSTATE_ACQUIRE);
        setState(pin, KSSTATE_STOP);
        for (auto& o : ov) {
            if (WaitForSingleObject(o.hEvent, 1000) == WAIT_OBJECT_0) continue;
            CancelIoEx(pin, &o);
            DWORD transferred = 0;
            GetOverlappedResult(pin, &o, &transferred, TRUE);
        }
    };

    DWORD err = 0;
    bool runningState = false;
    int cur = 0;
    while (!quit_ && !pace.fast()) {
        if (!running_) {
            if (runningState) {
                drain();
                runningState = false;
            }
            notifyApplied(false);
            if (!waitRunning()) break;
            continue;
        }
        if (!runningState) {
            setState(pin, KSSTATE_ACQUIRE);
            setState(pin, KSSTATE_PAUSE);
            pace.restart(PaceCheck::Clock::now());
            lost_.restart();
            for (int i = 0; i < n && !err; i++)
                if (!submit(i)) err = GetLastError();
            if (err || !setState(pin, KSSTATE_RUN)) {
                if (!err) err = GetLastError();
                drain(); // the packets queued before the failure
                break;
            }
            cur = 0;
            runningState = true;
            notifyApplied(true);
        }
        HANDLE hs[2] = {ov[cur].hEvent, wake_};
        DWORD w = WaitForMultipleObjects(2, hs, FALSE, 2000);
        if (w == WAIT_OBJECT_0 + 1) continue;
        if (w == WAIT_TIMEOUT) {
            err = ERROR_TIMEOUT;
            break;
        }
        DWORD got = 0;
        if (!GetOverlappedResult(pin, &ov[cur], &got, FALSE)) {
            err = GetLastError();
            break;
        }
        if (!submit(cur)) {
            err = GetLastError();
            break;
        }
        cur = (cur + 1) % n;
    }
    if (runningState) drain();
    for (auto& o : ov) CloseHandle(o.hEvent);
    if (pace.fast()) tooFast();
    finish(err, "standard stream");
}

} // namespace

std::unique_ptr<IOutput> createKsOutput(const KsSettings& s) {
    return std::make_unique<KsOutput>(s);
}

std::vector<DeviceEntry> listKsPins() {
    std::vector<DeviceEntry> out;
    for (auto& f : renderFilters()) {
        HANDLE h = openFilter(f.path);
        if (h == INVALID_HANDLE_VALUE) continue;
        KSPROPERTY p = ksProp(KSPROPSETID_Pin, KSPROPERTY_PIN_CTYPES, KSPROPERTY_TYPE_GET);
        ULONG n = 0;
        ksIoctl(h, IOCTL_KS_PROPERTY, &p, sizeof p, &n, sizeof n);
        for (ULONG pin = 0; pin < n; pin++) {
            PinInfo pi = pinInfo(h, pin);
            if (!pi.pcmRender) continue;
            std::string name = f.name;
            if (!pi.name.empty()) name += " · " + pi.name;
            name += f.realtime && pi.looped ? " [WaveRT]" : " [Standard]";
            out.push_back({toUtf8(f.path) + "|" + std::to_string(pin), name, f.container});
        }
        CloseHandle(h);
    }
    return out;
}

} // namespace camel::audio
