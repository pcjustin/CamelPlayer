// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/settings/Settings.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <limits>
#include <cmath>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <sstream>
#include <thread>

#include "Common/platform/Environment.h"
#include "Common/platform/Files.h"
#include "Common/platform/Folders.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Threads.h"
#include "Common/util/Log.h"

namespace camel {

using audio::SampleType;
using nlohmann::json;

const char* backendId(Backend b) {
    switch (b) {
    case Backend::Wasapi:
        return "wasapi";
    case Backend::Asio:
        return "asio";
    case Backend::Ks:
        return "ks";
    case Backend::Network:
        return "network";
    case Backend::AirPlay:
        return "airplay";
    case Backend::HQPlayer:
        return "hqplayer";
    case Backend::CoreAudio:
        return "coreaudio";
    }
    return "wasapi";
}

const char* backendName(Backend b) {
    switch (b) {
    case Backend::Wasapi:
        return "WASAPI";
    case Backend::Asio:
        return "ASIO";
    case Backend::Ks:
        return "Kernel Streaming";
    case Backend::Network:
        return "UPnP";
    case Backend::AirPlay:
        return "AirPlay";
    case Backend::HQPlayer:
        return "HQPlayer";
    case Backend::CoreAudio:
        return "CoreAudio";
    }
    return "?";
}

bool backendFromId(std::string_view id, Backend& out) {
    for (Backend b :
         {Backend::Wasapi, Backend::Asio, Backend::Ks, Backend::Network, Backend::AirPlay, Backend::HQPlayer, Backend::CoreAudio})
        if (id == backendId(b)) {
            out = b;
            return true;
        }
    return false;
}

const char* ksModeId(KsMode m) {
    switch (m) {
    case KsMode::Auto:
        return "auto";
    case KsMode::WaveRtEvent:
        return "rtevent";
    case KsMode::WaveRtPoll:
        return "rtpoll";
    case KsMode::Standard:
        return "standard";
    }
    return "auto";
}

const char* dsdOutputId(DsdOutput d) {
    return d == DsdOutput::Native ? "native" : d == DsdOutput::Pcm ? "pcm" : "dop";
}

static DsdOutput dsdOutputFromId(std::string_view id, DsdOutput fallback) {
    return id == "native" ? DsdOutput::Native : id == "dop" ? DsdOutput::Dop : id == "pcm" ? DsdOutput::Pcm : fallback;
}

static uint32_t dsdPcmRateFrom(double rate) {
    for (uint32_t r : kDsdPcmRates)
        if (rate == r) return r;
    return 176400;
}

const char* resampleQualityId(ResampleQuality q) {
    return q == ResampleQuality::Quick ? "quick" : q == ResampleQuality::VeryHigh ? "veryhigh" : "high";
}

static ResampleQuality resampleQualityFromId(std::string_view id) {
    return id == "quick" ? ResampleQuality::Quick : id == "veryhigh" ? ResampleQuality::VeryHigh : ResampleQuality::High;
}

static KsMode ksModeFromId(std::string_view id) {
    for (KsMode m : {KsMode::Auto, KsMode::WaveRtEvent, KsMode::WaveRtPoll, KsMode::Standard})
        if (id == ksModeId(m)) return m;
    return KsMode::Auto;
}

const char* sampleTypeId(SampleType t) {
    switch (t) {
    case SampleType::Int16:
        return "16";
    case SampleType::Int24:
        return "24";
    case SampleType::Int24In32:
        return "24in32";
    case SampleType::Int32:
        return "32";
    case SampleType::Float32:
        return "f32";
    case SampleType::Dsd8:
        return ""; // never a fixed container
    }
    return "";
}

std::optional<SampleType> sampleTypeFromId(std::string_view id) {
    for (SampleType t : {SampleType::Int16, SampleType::Int24, SampleType::Int24In32, SampleType::Int32, SampleType::Float32})
        if (id == sampleTypeId(t)) return t;
    return std::nullopt;
}

static const char* periodId(WasapiPeriod p) {
    return p == WasapiPeriod::Minimum ? "minimum" : p == WasapiPeriod::Custom ? "custom" : "default";
}
static WasapiPeriod periodFromId(std::string_view id) {
    return id == "minimum" ? WasapiPeriod::Minimum : id == "custom" ? WasapiPeriod::Custom : WasapiPeriod::Default;
}

const wchar_t* mmcssTaskName(MmcssTask t) {
    return t == MmcssTask::ProAudio ? L"Pro Audio" : t == MmcssTask::Playback ? L"Playback" : nullptr;
}

static const char* mmcssTaskId(MmcssTask t) {
    return t == MmcssTask::Playback ? "playback" : t == MmcssTask::Disabled ? "disabled" : "proaudio";
}
static MmcssTask mmcssTaskFromId(std::string_view id) {
    return id == "playback" ? MmcssTask::Playback : id == "disabled" ? MmcssTask::Disabled : MmcssTask::ProAudio;
}
static const char* mmcssPriorityId(MmcssPriority p) {
    return p == MmcssPriority::Normal ? "normal" : p == MmcssPriority::Critical ? "critical" : "high";
}
static MmcssPriority mmcssPriorityFromId(std::string_view id) {
    return id == "normal" ? MmcssPriority::Normal : id == "critical" ? MmcssPriority::Critical : MmcssPriority::High;
}

static uint32_t fixedRateFrom(double rate) {
    for (uint32_t r : kFixedRates)
        if (rate == r) return r;
    return 0;
}

static uint32_t maxDsdRateFrom(double rate) {
    for (uint32_t r : kMaxDsdRates)
        if (rate == r) return r;
    return 0;
}

static constexpr const char* kEqKindIds[] = {"peaking",  "lowShelf", "highShelf", "lowPass",
                                             "highPass", "bandPass", "notch",     "allPass"};
static constexpr const char* kEqChannelIds[] = {"all", "left", "right"};
static constexpr const char* kCrossfeedPresetIds[] = {"default", "chuMoy", "janMeier", "custom"};
static constexpr const char* kDspNodeIds[] = {"eq", "crossfeed", "convolution"};
static constexpr const char* kReplayGainModeIds[] = {"off", "track", "album", "auto"};
static constexpr const char* kScanSpeedIds[] = {"low", "medium", "high"};
static constexpr const char* kAlbumOrderIds[] = {"title", "artist", "year", "added"};
static constexpr const char* kTrackOrderIds[] = {"title", "artist", "album", "year", "duration", "added"};

double volumeDb(const VolumeSettings& volume) {
    if (volume.mode != VolumeMode::Software) return 0.0;
    return volume.muted ? -std::numeric_limits<double>::infinity() : volume.db;
}

std::pair<uint32_t, double> crossfeedValues(const CrossfeedSettings& crossfeed) {
    switch (crossfeed.preset) {
    case CrossfeedPreset::ChuMoy:
        return {700, 6.0};
    case CrossfeedPreset::JanMeier:
        return {650, 9.5};
    case CrossfeedPreset::Custom:
        return {crossfeed.cutoffHz, crossfeed.feedDb};
    default:
        return {700, 4.5};
    }
}

OutputDsp outputDsp(const Settings& s) {
    OutputDsp dsp{s.eq, s.crossfeed, s.convolution, s.dspOrder, s.replayGain};
    dsp.eq.presets.clear();
    return dsp;
}

void setOutputDsp(Settings& s, const OutputDsp& dsp) {
    auto presets = std::move(s.eq.presets);
    s.eq = dsp.eq;
    s.eq.presets = std::move(presets);
    s.crossfeed = dsp.crossfeed;
    s.convolution = dsp.convolution;
    s.dspOrder = dsp.dspOrder;
    s.replayGain = dsp.replayGain;
}

ZoneChoices zoneChoices(const Settings& s) {
    return {s.shuffle, s.repeat, s.crossfade, s.autoplay};
}

void setZoneChoices(Settings& s, const ZoneChoices& choices) {
    s.shuffle = choices.shuffle;
    s.repeat = choices.repeat;
    s.crossfade = choices.crossfade;
    s.autoplay = choices.autoplay;
}

std::vector<EqBand> defaultEqBands() {
    return {{EqKind::LowShelf, EqChannels::All, 12, 100.0},
            {EqKind::Peaking, EqChannels::All, 12, 400.0},
            {EqKind::Peaking, EqChannels::All, 12, 1000.0},
            {EqKind::Peaking, EqChannels::All, 12, 4000.0},
            {EqKind::HighShelf, EqChannels::All, 12, 10000.0}};
}

static json eqBandsJson(const std::vector<EqBand>& bands) {
    json out = json::array();
    for (const auto& b : bands)
        out.push_back({{"type", kEqKindIds[int(b.kind) - 1]},
                       {"channels", kEqChannelIds[int(b.channels)]},
                       {"slope", b.slope},
                       {"frequency", b.frequencyHz},
                       {"gain", b.gainDb},
                       {"q", b.q},
                       {"enabled", b.enabled}});
    return out;
}

// A number between `minimum` and `maximum`, else `def`.
static double num(const json& o, const char* k, double def, double minimum, double maximum) {
    if (!o.contains(k) || !o[k].is_number()) return def;
    const double value = o[k].get<double>();
    return std::isfinite(value) && value >= minimum && value <= maximum ? value : def;
}

// Bands that cannot be read are dropped; `fallback` stands in for a missing or unreadable list.
static std::vector<EqBand> eqBandsFrom(const json& list, const std::vector<EqBand>& fallback) {
    if (!list.is_array()) return fallback;
    std::vector<EqBand> bands;
    for (const auto& item : list) {
        if (!item.is_object()) continue;
        EqBand band;
        // value() throws for a key of another type; a band that cannot be read is dropped instead.
        const auto text = [&](const char* key, const char* fallbackText) -> std::string {
            return item.contains(key) && item[key].is_string() ? item[key].get<std::string>() : fallbackText;
        };
        const auto kind = std::ranges::find(kEqKindIds, text("type", ""));
        if (kind == std::end(kEqKindIds)) continue;
        band.kind = EqKind(kind - std::begin(kEqKindIds) + 1);
        const auto channels = std::ranges::find(kEqChannelIds, text("channels", "all"));
        band.channels = channels == std::end(kEqChannelIds) ? EqChannels::All : EqChannels(channels - std::begin(kEqChannelIds));
        const double slope = num(item, "slope", 12, 6, 48);
        band.slope = std::fmod(slope, 6.0) == 0.0 ? uint32_t(slope) : 12;
        band.frequencyHz = num(item, "frequency", 1000.0, EqBand::kMinFrequencyHz, EqBand::kMaxFrequencyHz);
        band.gainDb = num(item, "gain", 0.0, EqBand::kMinGainDb, EqBand::kMaxGainDb);
        band.q = num(item, "q", 0.71, EqBand::kMinQ, EqBand::kMaxQ);
        band.enabled = !item.contains("enabled") || !item["enabled"].is_boolean() || item["enabled"].get<bool>();
        bands.push_back(band);
    }
    return bands;
}

static std::string str(const json& o, const char* k, const std::string& def);
static bool boolean(const json& o, const char* k, bool def);

// Without the presets, which only the top level keeps.
static json eqJson(const EqSettings& e) {
    return {{"enabled", e.enabled}, {"bands", eqBandsJson(e.bands)}, {"preset", e.preset}};
}

static void readEq(const json& e, EqSettings& eq) {
    eq.enabled = boolean(e, "enabled", false);
    eq.bands = eqBandsFrom(e.contains("bands") ? e["bands"] : json(), defaultEqBands());
    eq.preset = str(e, "preset", "");
}

static json crossfeedJson(const CrossfeedSettings& c) {
    return {{"enabled", c.enabled}, {"preset", kCrossfeedPresetIds[int(c.preset)]}, {"cutoff", c.cutoffHz}, {"feed", c.feedDb}};
}

static void readCrossfeed(const json& c, CrossfeedSettings& crossfeed) {
    const CrossfeedSettings defaults;
    crossfeed.enabled = boolean(c, "enabled", false);
    const auto preset = std::ranges::find(kCrossfeedPresetIds, str(c, "preset", "default"));
    crossfeed.preset =
        preset == std::end(kCrossfeedPresetIds) ? defaults.preset : CrossfeedPreset(preset - std::begin(kCrossfeedPresetIds));
    if (c.contains("cutoff") && c["cutoff"].is_number_unsigned() &&
        c["cutoff"].get<uint32_t>() >= CrossfeedSettings::kMinCutoffHz &&
        c["cutoff"].get<uint32_t>() <= CrossfeedSettings::kMaxCutoffHz)
        crossfeed.cutoffHz = c["cutoff"].get<uint32_t>();
    if (c.contains("feed") && c["feed"].is_number() && c["feed"].get<double>() >= CrossfeedSettings::kMinFeedDb &&
        c["feed"].get<double>() <= CrossfeedSettings::kMaxFeedDb)
        crossfeed.feedDb = c["feed"].get<double>();
}

static json convolutionJson(const ConvolutionSettings& c) {
    return {{"enabled", c.enabled}, {"file", c.file}};
}

static void readConvolution(const json& c, ConvolutionSettings& convolution) {
    convolution.enabled = boolean(c, "enabled", false);
    convolution.file = str(c, "file", "");
}

static json replayGainJson(const ReplayGainSettings& r) {
    return {{"mode", kReplayGainModeIds[int(r.mode)]},
            {"preamp", r.preampDb},
            {"noValuePreamp", r.noValuePreampDb},
            {"preventClipping", r.preventClipping}};
}

static void readReplayGain(const json& r, ReplayGainSettings& replayGain) {
    const auto mode = std::ranges::find(kReplayGainModeIds, str(r, "mode", "off"));
    replayGain.mode =
        mode == std::end(kReplayGainModeIds) ? ReplayGainMode::Off : ReplayGainMode(mode - std::begin(kReplayGainModeIds));
    replayGain.preampDb = num(r, "preamp", 0.0, ReplayGainSettings::kMinPreampDb, ReplayGainSettings::kMaxPreampDb);
    replayGain.noValuePreampDb = num(r, "noValuePreamp", 0.0, ReplayGainSettings::kMinPreampDb, ReplayGainSettings::kMaxPreampDb);
    replayGain.preventClipping = boolean(r, "preventClipping", true);
}

static json dspOrderJson(const audio::DspOrder& order) {
    json out = json::array();
    for (const auto node : order) out.push_back(kDspNodeIds[int(node) - 1]);
    return out;
}

// An order that does not name each node once is ignored.
static void readDspOrder(const json& list, audio::DspOrder& dspOrder) {
    if (!list.is_array() || list.size() != 3) return;
    audio::DspOrder order = audio::kDefaultDspOrder;
    for (size_t i = 0; i < 3; ++i) {
        const auto& item = list[i];
        const auto id = std::ranges::find(kDspNodeIds, item.is_string() ? item.get<std::string>() : std::string());
        if (id == std::end(kDspNodeIds)) return;
        order[i] = audio::DspNode(id - std::begin(kDspNodeIds) + 1);
    }
    auto sorted = order;
    std::ranges::sort(sorted);
    if (sorted == audio::kDefaultDspOrder) dspOrder = order;
}

static json dspJson(const OutputDsp& d) {
    return {{"eq", eqJson(d.eq)},
            {"crossfeed", crossfeedJson(d.crossfeed)},
            {"convolution", convolutionJson(d.convolution)},
            {"order", dspOrderJson(d.dspOrder)},
            {"replayGain", replayGainJson(d.replayGain)}};
}

static OutputDsp dspFrom(const json& d) {
    OutputDsp dsp;
    if (d.contains("eq") && d["eq"].is_object()) readEq(d["eq"], dsp.eq);
    if (d.contains("crossfeed") && d["crossfeed"].is_object()) readCrossfeed(d["crossfeed"], dsp.crossfeed);
    if (d.contains("convolution") && d["convolution"].is_object()) readConvolution(d["convolution"], dsp.convolution);
    if (d.contains("order")) readDspOrder(d["order"], dsp.dspOrder);
    if (d.contains("replayGain") && d["replayGain"].is_object()) readReplayGain(d["replayGain"], dsp.replayGain);
    return dsp;
}

static json timingJson(const PlaybackTiming& t) {
    return {{"predecodeSeconds", t.predecodeSeconds},
            {"formatChangeSilenceMs", t.formatChangeSilenceMs},
            {"releaseAfterPauseSeconds", t.releaseAfterPauseSeconds}};
}

// What `read` takes from the backend in use's own settings; `otherwise` with AirPlay and HQPlayer, which have none of
// them, and with WASAPI or CoreAudio in shared mode, whose format the system decides.
template <class Read, class T> static T fromDevice(const Settings& s, Read read, T otherwise) {
    switch (s.backend) {
    case Backend::Wasapi:
        return s.wasapi.shared ? otherwise : read(s.wasapi);
    case Backend::Asio:
        return read(s.asio);
    case Backend::Ks:
        return read(s.ks);
    case Backend::Network:
        return read(s.network);
    case Backend::CoreAudio:
        return s.coreaudio.shared ? otherwise : read(s.coreaudio);
    case Backend::AirPlay:
    case Backend::HQPlayer:
        break;
    }
    return otherwise;
}

uint32_t fixedRate(const Settings& s) {
    return fromDevice(s, [](const auto& b) { return b.fixedRate; }, uint32_t{0});
}

Upsampling upsampling(const Settings& s) {
    return fromDevice(s, [](const auto& b) { return b.upsampling; }, Upsampling::Off);
}

uint32_t upsamplingMultiple(const Settings& s) {
    return fromDevice(s, [](const auto& b) { return b.upsamplingMultiple; }, s.wasapi.upsamplingMultiple);
}

ResampleFilter resampleFilter(const Settings& s) {
    if (s.backend == Backend::Wasapi && s.wasapi.shared) return {.quality = s.wasapi.sharedResampleQuality};
    if (s.backend == Backend::CoreAudio && s.coreaudio.shared) return {.quality = s.coreaudio.sharedResampleQuality};
    return fromDevice(s, [](const auto& b) { return b.filter; }, ResampleFilter{.quality = s.resampleQuality});
}

DsdUpsamplingSettings dsdUpsampling(const Settings& s) {
    return fromDevice(
        s, [](const auto& b) { return b.dsdOutput == DsdOutput::Pcm ? DsdUpsamplingSettings{} : b.dsdUpsampling; },
        DsdUpsamplingSettings{});
}

bool dspOnDsd(const Settings& s) {
    return fromDevice(s, [&s](const auto& b) { return b.dsdOutput != DsdOutput::Pcm && (b.dspOnDsd || s.mono); }, false);
}

uint32_t maxSampleRate(const Settings& s) {
    return fromDevice(s, [](const auto& b) { return b.maxSampleRate; }, uint32_t{0});
}

uint32_t maxDsdByteRate(const Settings& s) {
    return fromDevice(s, [](const auto& b) { return dsdByteRate(b.maxDsdRate); }, uint32_t{0});
}

const PlaybackTiming& timing(const Settings& s) {
    return s.backend == Backend::Asio        ? s.asio.timing
           : s.backend == Backend::Ks        ? s.ks.timing
           : s.backend == Backend::Network   ? s.network.timing
           : s.backend == Backend::AirPlay   ? s.airplay.timing
           : s.backend == Backend::HQPlayer  ? s.hqplayer.timing
           : s.backend == Backend::CoreAudio ? s.coreaudio.timing
                                             : s.wasapi.timing;
}

bool sharedMode(const Settings& s) {
    return (s.backend == Backend::Wasapi && s.wasapi.shared) || (s.backend == Backend::CoreAudio && s.coreaudio.shared);
}

audio::DecoderKind decoderFor(const DecoderByFormat& choices, audio::AudioFormat format) {
    if (format == audio::AudioFormat::Dts) format = audio::AudioFormat::Wav; // DTS-CD is read by the WAVE decoder
    return choices[format].value_or(audio::defaultDecoder(format));
}

static std::string str(const json& o, const char* k, const std::string& def) {
    return o.contains(k) && o[k].is_string() ? o[k].get<std::string>() : def;
}

static int integer(const json& o, const char* k, int def, int minimum, int maximum) {
    const double value = num(o, k, def, minimum, maximum);
    return std::trunc(value) == value ? int(value) : def;
}

static bool boolean(const json& o, const char* k, bool def) {
    return o.contains(k) && o[k].is_boolean() ? o[k].get<bool>() : def;
}

static constexpr const char* kUpsamplingIds[] = {"off", "integerHighest", "integerMultiple", "anyHighest"};
static constexpr const char* kPhaseIds[] = {"linear", "intermediate", "minimum"};
static constexpr const char* kPassbandIds[] = {"standard", "steep", "gentle"};
static constexpr const char* kDsdUpsamplingIds[] = {"off", "highest", "multiple", "set"};

template <class T, size_t N> static T fromIds(const json& o, const char* k, const char* const (&ids)[N]) {
    const auto found = std::ranges::find(ids, str(o, k, ids[0]));
    return found == std::end(ids) ? T{} : T(found - std::begin(ids));
}

// An output's sample-rate choice, limits and filter, as WASAPI, ASIO, KS, CoreAudio and network players keep them.
template <class T> static json rateJson(const T& t) {
    return {{"fixedRate", t.fixedRate},
            {"maxSampleRate", t.maxSampleRate},
            {"maxDsdRate", t.maxDsdRate},
            {"dsdPcmRate", t.dsdPcmRate},
            {"upsampling", kUpsamplingIds[int(t.upsampling)]},
            {"upsamplingMultiple", t.upsamplingMultiple},
            {"filter",
             {{"quality", resampleQualityId(t.filter.quality)},
              {"phase", kPhaseIds[int(t.filter.phase)]},
              {"passband", kPassbandIds[int(t.filter.passband)]},
              {"modulatorOrder", t.filter.modulatorOrder}}},
            {"dsdUpsampling",
             {{"mode", kDsdUpsamplingIds[int(t.dsdUpsampling.mode)]},
              {"multiple", t.dsdUpsampling.multiple},
              {"rate", t.dsdUpsampling.rate},
              {"pcm", t.dsdUpsampling.pcm}}},
            {"dspOnDsd", t.dspOnDsd}};
}

// `value` when `choices` has it, else the first choice.
template <size_t N> static uint32_t oneOf(int value, const uint32_t (&choices)[N]) {
    return std::ranges::find(choices, uint32_t(value)) != std::end(choices) ? uint32_t(value) : choices[0];
}

// An output saved before it had a filter of its own starts from `quality`, the one every output resampled with.
template <class T> static void readRate(const json& o, T& t, ResampleQuality quality) {
    t.fixedRate = fixedRateFrom(num(o, "fixedRate", 0, 0, 1e7));
    t.maxSampleRate = fixedRateFrom(num(o, "maxSampleRate", 0, 0, 1e7));
    t.maxDsdRate = maxDsdRateFrom(num(o, "maxDsdRate", 0, 0, 1e4));
    t.dsdPcmRate = dsdPcmRateFrom(num(o, "dsdPcmRate", 176400, 0, 1e7));
    t.upsampling = fromIds<Upsampling>(o, "upsampling", kUpsamplingIds);
    const auto multiple = uint32_t(integer(o, "upsamplingMultiple", 2, 2, 8));
    t.upsamplingMultiple = std::ranges::find(kUpsamplingMultiples, multiple) != std::end(kUpsamplingMultiples) ? multiple : 2;
    const json& filter = o.contains("filter") && o["filter"].is_object() ? o["filter"] : json::object();
    t.filter.quality = filter.contains("quality") ? resampleQualityFromId(str(filter, "quality", "high")) : quality;
    t.filter.phase = fromIds<FilterPhase>(filter, "phase", kPhaseIds);
    t.filter.passband = fromIds<FilterPassband>(filter, "passband", kPassbandIds);
    t.filter.modulatorOrder = integer(filter, "modulatorOrder", 7, 5, 7) == 5 ? 5 : 7;
    const json& dsd = o.contains("dsdUpsampling") && o["dsdUpsampling"].is_object() ? o["dsdUpsampling"] : json::object();
    t.dsdUpsampling.mode = fromIds<DsdUpsampling>(dsd, "mode", kDsdUpsamplingIds);
    t.dsdUpsampling.multiple = oneOf(integer(dsd, "multiple", 2, 2, 4), kDsdUpsamplingMultiples);
    t.dsdUpsampling.rate = oneOf(integer(dsd, "rate", 128, 128, 256), kDsdSetRates);
    t.dsdUpsampling.pcm = boolean(dsd, "pcm", false);
    t.dspOnDsd = boolean(o, "dspOnDsd", false);
}

static void readTiming(const json& o, PlaybackTiming& t) {
    t.predecodeSeconds = uint32_t(integer(o, "predecodeSeconds", 10, 1, 60));
    t.formatChangeSilenceMs = uint32_t(integer(o, "formatChangeSilenceMs", 0, 0, 2000));
    t.releaseAfterPauseSeconds = uint32_t(integer(o, "releaseAfterPauseSeconds", int(t.releaseAfterPauseSeconds), 0, 3600));
}

static const char* volumeModeId(VolumeMode mode) {
    return mode == VolumeMode::Software ? "software" : mode == VolumeMode::Player ? "player" : "fixed";
}

static VolumeMode volumeModeFromId(const std::string& id) {
    return id == "software" ? VolumeMode::Software : id == "player" ? VolumeMode::Player : VolumeMode::Fixed;
}

static json wasapiJson(const WasapiSettings& w) {
    json j = {{"device", w.deviceId},
              {"shareMode", w.shared ? "shared" : "exclusive"},
              {"sharedResampleQuality", resampleQualityId(w.sharedResampleQuality)},
              {"eventDriven", w.eventDriven},
              {"period", periodId(w.period)},
              {"customPeriodMs", w.customPeriodMs},
              {"sampleType", w.sampleType ? sampleTypeId(*w.sampleType) : ""},
              {"dsdOutput", dsdOutputId(w.dsdOutput)},
              {"pollBufferMs", w.pollBufferMs},
              {"mmcssTask", mmcssTaskId(w.mmcssTask)},
              {"mmcssPriority", mmcssPriorityId(w.mmcssPriority)}};
    j.update(rateJson(w));
    j.update(timingJson(w.timing));
    return j;
}

static void readWasapi(const json& o, WasapiSettings& w, ResampleQuality quality) {
    w.deviceId = str(o, "device", "");
    w.shared = str(o, "shareMode", "exclusive") == "shared";
    w.sharedResampleQuality = resampleQualityFromId(str(o, "sharedResampleQuality", "high"));
    w.eventDriven = boolean(o, "eventDriven", true);
    w.period = periodFromId(str(o, "period", "default"));
    w.customPeriodMs = num(o, "customPeriodMs", 10.0, 1.0, 500.0);
    w.sampleType = sampleTypeFromId(str(o, "sampleType", ""));
    w.dsdOutput = dsdOutputFromId(str(o, "dsdOutput", ""), DsdOutput::Dop);
    if (w.dsdOutput == DsdOutput::Native) w.dsdOutput = DsdOutput::Dop; // WASAPI has no native DSD
    readRate(o, w, quality);
    w.pollBufferMs = num(o, "pollBufferMs", 200.0, 20.0, 2000.0);
    w.mmcssTask = mmcssTaskFromId(str(o, "mmcssTask", ""));
    w.mmcssPriority = mmcssPriorityFromId(str(o, "mmcssPriority", ""));
    readTiming(o, w.timing);
}

static json coreaudioJson(const CoreAudioSettings& c) {
    json j = {{"device", c.deviceId},
              {"shareMode", c.shared ? "shared" : "exclusive"},
              {"sharedResampleQuality", resampleQualityId(c.sharedResampleQuality)},
              {"dsdOutput", dsdOutputId(c.dsdOutput)}};
    j.update(rateJson(c));
    j.update(timingJson(c.timing));
    return j;
}

static void readCoreAudio(const json& o, CoreAudioSettings& c, ResampleQuality quality) {
    c.deviceId = str(o, "device", "");
    c.shared = str(o, "shareMode", "exclusive") == "shared";
    c.sharedResampleQuality = resampleQualityFromId(str(o, "sharedResampleQuality", "high"));
    c.dsdOutput = dsdOutputFromId(str(o, "dsdOutput", ""), DsdOutput::Dop);
    if (c.dsdOutput == DsdOutput::Native) c.dsdOutput = DsdOutput::Dop;
    readRate(o, c, quality);
    readTiming(o, c.timing);
}

static json asioJson(const AsioSettings& a) {
    json j = {{"driver", a.driverClsid},
              {"bufferSize", a.bufferSize},
              {"outLeft", a.outLeft},
              {"outRight", a.outRight},
              {"dsdOutput", dsdOutputId(a.dsdOutput)}};
    j.update(rateJson(a));
    j.update(timingJson(a.timing));
    return j;
}

static void readAsio(const json& o, AsioSettings& a, ResampleQuality quality) {
    a.driverClsid = str(o, "driver", "");
    a.bufferSize = integer(o, "bufferSize", 0, 0, 65536);
    a.outLeft = integer(o, "outLeft", 0, 0, 63);
    a.outRight = integer(o, "outRight", 1, 0, 63);
    a.dsdOutput = dsdOutputFromId(str(o, "dsdOutput", ""), DsdOutput::Native);
    readRate(o, a, quality);
    readTiming(o, a.timing);
}

static json ksJson(const KsSettings& k) {
    json j = {{"device", k.deviceId},
              {"mode", ksModeId(k.mode)},
              {"bufferMs", k.bufferMs},
              {"packetCount", k.packetCount},
              {"packetMs", k.packetMs},
              {"sampleType", k.sampleType ? sampleTypeId(*k.sampleType) : ""},
              {"dsdOutput", dsdOutputId(k.dsdOutput)},
              {"mmcssTask", mmcssTaskId(k.mmcssTask)},
              {"mmcssPriority", mmcssPriorityId(k.mmcssPriority)}};
    j.update(rateJson(k));
    j.update(timingJson(k.timing));
    return j;
}

static void readKs(const json& o, KsSettings& k, ResampleQuality quality) {
    k.deviceId = str(o, "device", "");
    k.mode = ksModeFromId(str(o, "mode", "auto"));
    k.bufferMs = num(o, "bufferMs", 20.0, 2.0, 1000.0);
    k.packetCount = integer(o, "packetCount", 4, 2, 16);
    k.packetMs = num(o, "packetMs", 10.0, 1.0, 200.0);
    k.sampleType = sampleTypeFromId(str(o, "sampleType", ""));
    k.dsdOutput = dsdOutputFromId(str(o, "dsdOutput", ""), DsdOutput::Dop);
    if (k.dsdOutput == DsdOutput::Native) k.dsdOutput = DsdOutput::Dop; // Windows defines no KS DSD format
    readRate(o, k, quality);
    k.mmcssTask = mmcssTaskFromId(str(o, "mmcssTask", ""));
    k.mmcssPriority = mmcssPriorityFromId(str(o, "mmcssPriority", ""));
    readTiming(o, k.timing);
}

static json networkJson(const NetworkSettings& n) {
    json j = {{"player", n.udn}, {"maxBits", n.maxBits}, {"dsdOutput", dsdOutputId(n.dsdOutput)}, {"gapless", n.gapless}};
    j.update(rateJson(n));
    j.update(timingJson(n.timing));
    return j;
}

static void readNetwork(const json& o, NetworkSettings& n, ResampleQuality quality) {
    n.udn = str(o, "player", "");
    readRate(o, n, quality);
    n.maxBits = integer(o, "maxBits", 0, 0, 16) == 16 ? 16 : 0;
    n.dsdOutput = dsdOutputFromId(str(o, "dsdOutput", ""), DsdOutput::Native);
    n.gapless = boolean(o, "gapless", true);
    readTiming(o, n.timing);
}

static const char* const kAirPlayChannelIds[] = {"stereo", "left", "right"};

static json airplayJson(const AirPlaySettings& a) {
    json j = {{"receiver", a.deviceId}, {"channels", kAirPlayChannelIds[int(a.channels)]}};
    j.update(timingJson(a.timing));
    return j;
}

static void readAirPlay(const json& o, AirPlaySettings& a) {
    a.deviceId = str(o, "receiver", "");
    const std::string channels = str(o, "channels", "stereo");
    a.channels = channels == "left"    ? AirPlayChannels::Left
                 : channels == "right" ? AirPlayChannels::Right
                                       : AirPlayChannels::Stereo;
    readTiming(o, a.timing);
}

static json hqplayerJson(const HQPlayerSettings& h) {
    return {{"address", h.address}, {"dsdOutput", dsdOutputId(h.dsdOutput)}, {"dsdPcmRate", h.dsdPcmRate}};
}

static void readHQPlayer(const json& o, HQPlayerSettings& h) {
    h.address = str(o, "address", "");
    h.dsdOutput = str(o, "dsdOutput", "") == dsdOutputId(DsdOutput::Pcm) ? DsdOutput::Pcm : DsdOutput::Native;
    h.dsdPcmRate = dsdPcmRateFrom(num(o, "dsdPcmRate", 176400, 0, 1e7));
}

constexpr const char* kRepeatIds[] = {"off", "one", "all"};

static RepeatMode repeatFromId(const std::string& id) {
    const auto found = std::ranges::find(kRepeatIds, id);
    return found == std::end(kRepeatIds) ? RepeatMode::Off : RepeatMode(found - std::begin(kRepeatIds));
}

static json crossfadeJson(const CrossfadeSettings& c) {
    return {{"enabled", c.enabled}, {"seconds", c.seconds}};
}

static CrossfadeSettings crossfadeFrom(const json& c) {
    CrossfadeSettings crossfade;
    crossfade.enabled = boolean(c, "enabled", false);
    const double seconds = num(c, "seconds", 3.0, CrossfadeSettings::kMinSeconds, CrossfadeSettings::kMaxSeconds);
    crossfade.seconds = std::round(seconds * 2.0) / 2.0;
    return crossfade;
}

static json zoneJson(const ZoneChoices& z) {
    return {{"shuffle", z.shuffle},
            {"repeat", kRepeatIds[int(z.repeat)]},
            {"crossfade", crossfadeJson(z.crossfade)},
            {"autoplay", z.autoplay}};
}

static ZoneChoices zoneFrom(const json& z) {
    ZoneChoices choices;
    choices.shuffle = boolean(z, "shuffle", false);
    choices.repeat = repeatFromId(str(z, "repeat", "off"));
    if (z.contains("crossfade") && z["crossfade"].is_object()) choices.crossfade = crossfadeFrom(z["crossfade"]);
    choices.autoplay = boolean(z, "autoplay", true);
    return choices;
}

static json outputJson(const SavedOutput& o) {
    json j = {{"backend", backendId(o.backend)},
              {"id", o.id},
              {"name", o.name},
              {"alias", o.alias},
              {"enabled", o.enabled},
              {"volumeMode", volumeModeId(o.volumeMode)},
              {"volumeDb", o.volumeDb},
              {"volumeMuted", o.volumeMuted}};
    j["parameters"] = o.backend == Backend::Network     ? networkJson(o.network)
                      : o.backend == Backend::AirPlay   ? airplayJson(o.airplay)
                      : o.backend == Backend::HQPlayer  ? hqplayerJson(o.hqplayer)
                      : o.backend == Backend::Asio      ? asioJson(o.asio)
                      : o.backend == Backend::Ks        ? ksJson(o.ks)
                      : o.backend == Backend::CoreAudio ? coreaudioJson(o.coreaudio)
                                                        : wasapiJson(o.wasapi);
    j["dsp"] = dspJson(o.dsp);
    j["zone"] = zoneJson(o.zone);
    if (!o.speakers.empty()) j["speakers"] = o.speakers;
    if (!o.airplayGroup.empty()) j["group"] = o.airplayGroup;
    if (!o.localGroup.empty()) j["localGroup"] = o.localGroup;
    if (!o.groupClock.empty()) j["groupClock"] = o.groupClock;
    if (o.groupDelayMs) j["groupDelayMs"] = o.groupDelayMs;
    if (!o.model.empty()) j["model"] = o.model;
    if (!o.mac.empty()) j["mac"] = o.mac;
    return j;
}

// An output saved before each had its own DSP takes `shared`, the one DSP of every output then, and one saved before
// zones `sharedZone` and `sharedVolume`, the one crossfade, autoplay and software volume of every output then.
static std::optional<SavedOutput> outputFrom(const json& o, const OutputDsp& shared, const ZoneChoices& sharedZone,
                                             const VolumeSettings& sharedVolume, ResampleQuality quality) {
    SavedOutput saved;
    if (!o.is_object() || !backendFromId(str(o, "backend", ""), saved.backend)) return std::nullopt;
    saved.id = str(o, "id", "");
    saved.name = str(o, "name", "");
    saved.model = str(o, "model", "");
    saved.mac = str(o, "mac", "");
    saved.alias = str(o, "alias", "");
    saved.enabled = boolean(o, "enabled", false);
    saved.volumeMode = volumeModeFromId(str(o, "volumeMode", "fixed"));
    saved.volumeDb = num(o, "volumeDb", sharedVolume.db, VolumeSettings::kMinDb, 0.0);
    saved.volumeMuted = boolean(o, "volumeMuted", sharedVolume.muted);
    saved.dsp = o.contains("dsp") && o["dsp"].is_object() ? dspFrom(o["dsp"]) : shared;
    saved.zone = o.contains("zone") && o["zone"].is_object() ? zoneFrom(o["zone"]) : sharedZone;
    if (o.contains("speakers") && o["speakers"].is_array())
        for (const auto& speaker : o["speakers"])
            if (speaker.is_string()) saved.speakers.push_back(speaker.get<std::string>());
    if (saved.backend == Backend::AirPlay && o.contains("group") && o["group"].is_array())
        for (const auto& member : o["group"])
            if (member.is_string() &&
                std::ranges::find(saved.airplayGroup, member.get<std::string>()) == saved.airplayGroup.end())
                saved.airplayGroup.push_back(member.get<std::string>());
    if (o.contains("localGroup") && o["localGroup"].is_array())
        for (const auto& member : o["localGroup"])
            if (member.is_string() && std::ranges::find(saved.localGroup, member.get<std::string>()) == saved.localGroup.end())
                saved.localGroup.push_back(member.get<std::string>());
    saved.groupClock = str(o, "groupClock", "");
    saved.groupDelayMs = int32_t(num(o, "groupDelayMs", 0.0, -SavedOutput::kMaxGroupDelayMs, SavedOutput::kMaxGroupDelayMs));
    const json& parameters = o.contains("parameters") && o["parameters"].is_object() ? o["parameters"] : json::object();
    if (saved.backend == Backend::Network)
        readNetwork(parameters, saved.network, quality);
    else if (saved.backend == Backend::AirPlay)
        readAirPlay(parameters, saved.airplay);
    else if (saved.backend == Backend::HQPlayer)
        readHQPlayer(parameters, saved.hqplayer);
    else if (saved.backend == Backend::Asio)
        readAsio(parameters, saved.asio, quality);
    else if (saved.backend == Backend::Ks)
        readKs(parameters, saved.ks, quality);
    else if (saved.backend == Backend::CoreAudio)
        readCoreAudio(parameters, saved.coreaudio, quality);
    else
        readWasapi(parameters, saved.wasapi, quality);
    saved.wasapi.deviceId = saved.asio.driverClsid = saved.ks.deviceId = saved.network.udn = saved.airplay.deviceId =
        saved.hqplayer.address = saved.coreaudio.deviceId = saved.id;
    return saved;
}

std::string toJson(const Settings& s) {
    json j;
    j["schema"] = Settings::kSchemaVersion;
    j["backend"] = backendId(s.backend);
    json decoders = json::object();
    for (const auto format : audio::kAllFormats)
        if (const auto decoder = s.decoderByFormat[format]) decoders[audio::formatId(format)] = audio::decoderId(*decoder);
    j["decoderByFormat"] = decoders;
    // A new key: it was "convertWhenUnsupported" while off by default, which is ignored so that conversion starts on
    // for everyone once; versions that know only the old key keep reading theirs.
    j["convertUnsupported"] = s.convertWhenUnsupported;
    j["resampleQuality"] = resampleQualityId(s.resampleQuality);
    j["convertDsdWhenUnsupported"] = s.convertDsdWhenUnsupported;
    j["language"] = s.language;
    j["closeAction"] = s.closeAction == CloseAction::Exit ? "exit" : "tray";
    j["theme"] = s.theme == Theme::Light   ? "light"
                 : s.theme == Theme::Dark  ? "dark"
                 : s.theme == Theme::Black ? "black"
                                           : "system";
    if (!s.accentColor.empty()) j["accentColor"] = s.accentColor;
    j["trayNoticeShown"] = s.trayNoticeShown;
    j["firstRunDone"] = s.firstRunDone;
    j["autoplay"] = s.autoplay;
    j["folderPlaysOn"] = s.folderPlaysOn;
    j["checkUpdates"] = s.checkUpdates;
    j["artistPictures"] = s.artistPictures == OnlineLookup::Allowed   ? "allowed"
                          : s.artistPictures == OnlineLookup::Refused ? "refused"
                                                                      : "ask";
    j["folderTree"] = s.folderTree;
    j["folderGrid"] = s.folderGrid;
    j["artistGrid"] = s.artistGrid;
    j["composerGrid"] = s.composerGrid;
    j["nowPlayingLyrics"] = s.nowPlayingLyrics;
    j["scanSpeed"] = kScanSpeedIds[int(s.scanSpeed)];
    j["waveform"] = {{"enabled", s.waveform.enabled},
                     {"anyTime", s.waveform.anyTime},
                     {"from", s.waveform.fromMinute},
                     {"to", s.waveform.toMinute}};
    j["trackColumns"] = {s.trackColumns.title, s.trackColumns.artist, s.trackColumns.album};
    j["libraryOrder"] = {{"albums", kAlbumOrderIds[int(s.libraryOrder.albums)]},
                         {"albumsDescending", s.libraryOrder.albumsDescending},
                         {"tracks", kTrackOrderIds[int(s.libraryOrder.tracks)]},
                         {"tracksDescending", s.libraryOrder.tracksDescending}};
    if (s.window)
        j["window"] = {{"x", s.window->x},
                       {"y", s.window->y},
                       {"width", s.window->width},
                       {"height", s.window->height},
                       {"maximized", s.window->maximized}};
    j["discord"] = {{"enabled", s.discord.enabled}, {"covers", s.discord.covers}};
    j["skippedVersion"] = s.skippedVersion;
    j["hotkeys"] = {{"playPause", {s.hotkeys.playPause.modifiers, s.hotkeys.playPause.key}},
                    {"previous", {s.hotkeys.previous.modifiers, s.hotkeys.previous.key}},
                    {"next", {s.hotkeys.next.modifiers, s.hotkeys.next.key}},
                    {"pauseAll", {s.hotkeys.pauseAll.modifiers, s.hotkeys.pauseAll.key}}};
    json presets = json::array();
    for (const auto& p : s.eq.presets) presets.push_back({{"name", p.name}, {"bands", eqBandsJson(p.bands)}});
    j["eq"] = eqJson(s.eq);
    j["eq"]["presets"] = presets;
    j["crossfeed"] = crossfeedJson(s.crossfeed);
    j["convolution"] = convolutionJson(s.convolution);
    j["mono"] = s.mono;
    j["volume"] = {{"mode", volumeModeId(s.volume.mode)}, {"db", s.volume.db}, {"muted", s.volume.muted}};
    j["replayGain"] = replayGainJson(s.replayGain);
    j["crossfade"] = crossfadeJson(s.crossfade);
    j["shuffle"] = s.shuffle;
    j["repeat"] = kRepeatIds[int(s.repeat)];
    j["dspOrder"] = dspOrderJson(s.dspOrder);
    j["lastFile"] = utf8Of(s.lastFile);
    j["wasapi"] = wasapiJson(s.wasapi);
    j["asio"] = asioJson(s.asio);
    j["ks"] = ksJson(s.ks);
    j["network"] = networkJson(s.network);
    j["airplay"] = airplayJson(s.airplay);
    j["hqplayer"] = hqplayerJson(s.hqplayer);
    j["coreaudio"] = coreaudioJson(s.coreaudio);
    j["outputs"] = json::array();
    for (const auto& output : s.outputs) j["outputs"].push_back(outputJson(output));
    if (!s.airplayGroup.empty()) j["airplayGroup"] = s.airplayGroup;
    if (!s.airplayLevels.empty()) {
        j["airplayLevels"] = json::object();
        for (const auto& [id, level] : s.airplayLevels) j["airplayLevels"][id] = {{"level", level.level}, {"muted", level.muted}};
    }
    j["followedDefault"] = s.followedDefault;
    j["role"] = s.role == Role::Control ? "control" : "play";
    j["controlled"] = {
        {"id", s.controlled.id}, {"name", s.controlled.name}, {"host", s.controlled.host}, {"port", s.controlled.port}};
    j["followedZone"] = s.followedZone;
    j["allowControl"] = s.allowControl;
    j["ownName"] = s.ownName;
    j["startWithWindowsAsked"] = s.startWithWindowsAsked;
    if (s.adoptOutputSets) j["adoptOutputSets"] = true;
    // Any text that is not UTF-8 is replaced rather than stopping every later save.
    return j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
}

Settings fromJson(const std::string& text) {
    json j = json::parse(text);
    if (!j.is_object()) throw std::invalid_argument("settings must be a JSON object");
    Settings s;
    if (j.contains("schema") && !j["schema"].is_number_integer()) throw std::invalid_argument("invalid settings schema");
    const int schema = j.contains("schema") ? j["schema"].get<int>() : 0;
    if (schema < 0 || schema > Settings::kSchemaVersion) throw std::invalid_argument("unsupported settings schema");
    backendFromId(str(j, "backend", "wasapi"), s.backend);
    // A choice survives only when that decoder is integrated for that format.
    auto choose = [&](std::string_view formatId, std::string_view decoderId) {
        audio::AudioFormat format{};
        audio::DecoderKind decoder = audio::DecoderKind::Sndfile;
        if (audio::formatFromId(formatId, format) && audio::decoderFromId(decoderId, decoder) && audio::supports(format, decoder))
            s.decoderByFormat[format] = decoder;
    };
    if (schema < 3) {
        if (j.contains("decoder") && j["decoder"].is_string()) choose("flac", j["decoder"].get<std::string>());
    } else if (j.contains("decoderByFormat") && j["decoderByFormat"].is_object()) {
        for (const auto& [formatId, decoderId] : j["decoderByFormat"].items())
            if (decoderId.is_string()) choose(formatId, decoderId.get<std::string>());
    }
    // "pcmBitsByFormat", the 16- or 24-bit choice for AAC and MP3 of earlier versions, is no longer read: a lossy stream
    // decodes to 24-bit PCM.
    s.convertWhenUnsupported = boolean(j, "convertUnsupported", true);
    s.resampleQuality = resampleQualityFromId(str(j, "resampleQuality", "high"));
    s.wasapi.filter.quality = s.asio.filter.quality = s.ks.filter.quality = s.network.filter.quality =
        s.coreaudio.filter.quality = s.resampleQuality;
    s.convertDsdWhenUnsupported = boolean(j, "convertDsdWhenUnsupported", false);
    s.language = str(j, "language", "");
    s.closeAction = str(j, "closeAction", "tray") == "exit" ? CloseAction::Exit : CloseAction::Tray;
    s.accentColor = str(j, "accentColor", "");
    const auto theme = str(j, "theme", "system");
    s.theme = theme == "light" ? Theme::Light : theme == "dark" ? Theme::Dark : theme == "black" ? Theme::Black : Theme::System;
    s.trayNoticeShown = boolean(j, "trayNoticeShown", false);
    s.firstRunDone = boolean(j, "firstRunDone", false);
    s.autoplay = boolean(j, "autoplay", true);
    s.folderPlaysOn = boolean(j, "folderPlaysOn", false);
    s.checkUpdates = boolean(j, "checkUpdates", true);
    const auto pictures = str(j, "artistPictures", "ask");
    s.artistPictures = pictures == "allowed"   ? OnlineLookup::Allowed
                       : pictures == "refused" ? OnlineLookup::Refused
                                               : OnlineLookup::Ask;
    s.folderTree = boolean(j, "folderTree", false);
    s.folderGrid = boolean(j, "folderGrid", false);
    s.artistGrid = boolean(j, "artistGrid", false);
    s.composerGrid = boolean(j, "composerGrid", false);
    s.nowPlayingLyrics = boolean(j, "nowPlayingLyrics", true);
    s.role = str(j, "role", "play") == "control" ? Role::Control : Role::Play;
    if (const auto c = j.find("controlled"); c != j.end() && c->is_object()) {
        s.controlled.id = str(*c, "id", "");
        s.controlled.name = str(*c, "name", "");
        s.controlled.host = str(*c, "host", "");
        if (const auto port = c->find("port");
            port != c->end() && port->is_number_unsigned() && port->get<uint64_t>() > 0 && port->get<uint64_t>() <= 65535)
            s.controlled.port = port->get<uint16_t>();
    }
    s.followedZone = str(j, "followedZone", "");
    s.allowControl = boolean(j, "allowControl", false);
    s.ownName = str(j, "ownName", "");
    s.startWithWindowsAsked = boolean(j, "startWithWindowsAsked", false);
    const auto speed = std::ranges::find(kScanSpeedIds, str(j, "scanSpeed", "low"));
    s.scanSpeed = speed == std::end(kScanSpeedIds) ? ScanSpeed::Low : ScanSpeed(speed - std::begin(kScanSpeedIds));
    if (const auto w = j.find("waveform"); w != j.end() && w->is_object()) {
        s.waveform.enabled = boolean(*w, "enabled", true);
        s.waveform.anyTime = boolean(*w, "anyTime", false);
        const auto minute = [&](const char* key, int fallback) {
            const auto value = w->find(key);
            return value != w->end() && value->is_number_integer() ? std::clamp(value->get<int>(), 0, 1439) : fallback;
        };
        s.waveform.fromMinute = minute("from", 60);
        s.waveform.toMinute = minute("to", 300);
    }
    if (const auto columns = j.find("trackColumns");
        columns != j.end() && columns->is_array() && columns->size() == 3 &&
        std::all_of(columns->begin(), columns->end(),
                    [](const json& c) { return c.is_number() && std::isfinite(c.get<double>()) && c.get<double>() > 0; }))
        s.trackColumns = {(*columns)[0].get<double>(), (*columns)[1].get<double>(), (*columns)[2].get<double>()};
    if (const auto order = j.find("libraryOrder"); order != j.end() && order->is_object()) {
        const auto albums = std::ranges::find(kAlbumOrderIds, str(*order, "albums", "title"));
        if (albums != std::end(kAlbumOrderIds)) s.libraryOrder.albums = AlbumOrder(albums - std::begin(kAlbumOrderIds));
        const auto tracks = std::ranges::find(kTrackOrderIds, str(*order, "tracks", "title"));
        if (tracks != std::end(kTrackOrderIds)) s.libraryOrder.tracks = TrackOrder(tracks - std::begin(kTrackOrderIds));
        s.libraryOrder.albumsDescending = boolean(*order, "albumsDescending", false);
        s.libraryOrder.tracksDescending = boolean(*order, "tracksDescending", false);
    }
    if (const auto window = j.find("window"); window != j.end() && window->is_object()) {
        const auto edge = [&](const char* name) {
            const auto v = window->find(name);
            return v != window->end() && v->is_number_integer() ? std::optional(v->get<int32_t>()) : std::nullopt;
        };
        const auto x = edge("x"), y = edge("y"), width = edge("width"), height = edge("height");
        if (x && y && width && height && *width > 0 && *height > 0)
            s.window = WindowPlace{*x, *y, *width, *height, boolean(*window, "maximized", false)};
    }
    if (j.contains("discord") && j["discord"].is_object()) {
        s.discord.enabled = boolean(j["discord"], "enabled", false);
        s.discord.covers = boolean(j["discord"], "covers", false);
    }
    s.skippedVersion = str(j, "skippedVersion", "");
    if (j.contains("hotkeys") && j["hotkeys"].is_object()) {
        const json& h = j["hotkeys"];
        const auto hotkey = [&](const char* name, Hotkey fallback) {
            if (!h.contains(name)) return fallback;
            const json& v = h[name];
            if (!v.is_array() || v.size() != 2 || !v[0].is_number_unsigned() || !v[1].is_number_unsigned() ||
                v[0].get<uint32_t>() > 15 || v[1].get<uint32_t>() > 0xFE)
                return fallback;
            return Hotkey{v[0].get<uint32_t>(), v[1].get<uint32_t>()};
        };
        const HotkeySettings defaults;
        s.hotkeys.playPause = hotkey("playPause", defaults.playPause);
        s.hotkeys.previous = hotkey("previous", defaults.previous);
        s.hotkeys.next = hotkey("next", defaults.next);
        s.hotkeys.pauseAll = hotkey("pauseAll", defaults.pauseAll);
    }
    if (j.contains("eq") && j["eq"].is_object()) {
        const json& e = j["eq"];
        readEq(e, s.eq);
        if (e.contains("presets") && e["presets"].is_array())
            for (const auto& p : e["presets"])
                if (p.is_object() && p.contains("name") && p["name"].is_string() && !p["name"].get<std::string>().empty())
                    s.eq.presets.push_back(
                        {p["name"].get<std::string>(), eqBandsFrom(p.contains("bands") ? p["bands"] : json(), {})});
    }
    if (j.contains("crossfeed") && j["crossfeed"].is_object()) readCrossfeed(j["crossfeed"], s.crossfeed);
    if (j.contains("convolution") && j["convolution"].is_object()) readConvolution(j["convolution"], s.convolution);
    s.mono = boolean(j, "mono", false);
    if (j.contains("volume") && j["volume"].is_object()) {
        const json& v = j["volume"];
        s.volume.mode = volumeModeFromId(str(v, "mode", "fixed"));
        s.volume.db = num(v, "db", 0.0, VolumeSettings::kMinDb, 0.0);
        s.volume.muted = boolean(v, "muted", false);
    }
    if (j.contains("replayGain") && j["replayGain"].is_object()) readReplayGain(j["replayGain"], s.replayGain);
    if (j.contains("crossfade") && j["crossfade"].is_object()) s.crossfade = crossfadeFrom(j["crossfade"]);
    s.shuffle = boolean(j, "shuffle", false);
    s.repeat = repeatFromId(str(j, "repeat", "off"));
    if (j.contains("dspOrder")) readDspOrder(j["dspOrder"], s.dspOrder);
    s.lastFile = pathFromUtf8(str(j, "lastFile", ""));
    if (j.contains("wasapi") && j["wasapi"].is_object()) readWasapi(j["wasapi"], s.wasapi, s.resampleQuality);
    if (j.contains("asio") && j["asio"].is_object()) readAsio(j["asio"], s.asio, s.resampleQuality);
    if (j.contains("ks") && j["ks"].is_object()) readKs(j["ks"], s.ks, s.resampleQuality);
    if (j.contains("network") && j["network"].is_object()) readNetwork(j["network"], s.network, s.resampleQuality);
    if (j.contains("airplay") && j["airplay"].is_object()) readAirPlay(j["airplay"], s.airplay);
    if (j.contains("hqplayer") && j["hqplayer"].is_object()) readHQPlayer(j["hqplayer"], s.hqplayer);
    if (j.contains("coreaudio") && j["coreaudio"].is_object()) readCoreAudio(j["coreaudio"], s.coreaudio, s.resampleQuality);
    if (j.contains("outputs") && j["outputs"].is_array()) {
        const OutputDsp shared = outputDsp(s);
        const ZoneChoices sharedZone = zoneChoices(s);
        for (const auto& item : j["outputs"])
            if (auto output = outputFrom(item, shared, sharedZone, s.volume, s.resampleQuality))
                s.outputs.push_back(std::move(*output));
    }
    if (j.contains("airplayGroup") && j["airplayGroup"].is_array())
        for (const auto& id : j["airplayGroup"])
            if (id.is_string() && std::ranges::find(s.airplayGroup, id.get<std::string>()) == s.airplayGroup.end())
                s.airplayGroup.push_back(id.get<std::string>());
    if (j.contains("airplayLevels") && j["airplayLevels"].is_object())
        for (const auto& [id, level] : j["airplayLevels"].items())
            if (level.is_object())
                s.airplayLevels[id] = {uint32_t(integer(level, "level", 33, 0, 100)), boolean(level, "muted", false)};
    // The group last played, while another output is in use, is its first receiver's, as each receiver keeps its own
    // since zones.
    if (s.backend != Backend::AirPlay && s.airplayGroup.size() > 1)
        for (auto& output : s.outputs)
            if (output.backend == Backend::AirPlay && output.id == s.airplayGroup.front() && output.airplayGroup.empty())
                output.airplayGroup = s.airplayGroup;
    s.followedDefault = str(j, "followedDefault", "");
    s.adoptOutputSets = schema < 4 || boolean(j, "adoptOutputSets", false);
    s.adoptQueueChoices = schema < 5; // the Server takes them as it restores the queue, at the start that read them
    return s;
}

std::filesystem::path dataDirectory() {
    // Measurements (docs/Plan.md §12.1) run against a separate data folder so the user's library stays untouched.
    const auto measured = platform::environmentPath("CAMELPLAYER_DATA");
    auto chosen = measured.empty() ? chosenDataFolder() : std::filesystem::path();
    // The answer is kept, for as long as the variable and the choice are the same and the folder is there: finding and
    // creating it again took most of a millisecond a call.
    const std::pair askedFor(measured.native(), chosen.native());
    static std::mutex mutex;
    static std::pair<std::filesystem::path::string_type, std::filesystem::path::string_type> keptFor;
    static std::filesystem::path kept;
    std::error_code ec;
    {
        std::scoped_lock lock(mutex);
        if (!kept.empty() && keptFor == askedFor && std::filesystem::is_directory(kept, ec)) return kept;
    }
    std::filesystem::path dir;
    if (!measured.empty()) {
        dir = measured;
    } else if (!chosen.empty()) {
        // Never made again: a drive not plugged in, or given another letter, would start an empty library. Gone while
        // CamelPlayer runs, it stays the data folder, which then cannot be written, rather than none, which would put
        // the files in the working directory.
        if (!std::filesystem::is_directory(chosen, ec)) {
            std::scoped_lock lock(mutex);
            return keptFor == askedFor ? kept : std::filesystem::path{};
        }
        dir = std::move(chosen);
    } else {
        dir = defaultDataFolderWithItsParentMade();
    }
    if (dir.empty()) return {}; // never fall back to the working directory, which may be the program folder
    std::filesystem::create_directories(dir, ec);
    if (!std::filesystem::is_directory(dir, ec)) return {};
    std::scoped_lock lock(mutex);
    keptFor = askedFor;
    kept = dir;
    return dir;
}

Settings newSettings() {
    Settings s;
#if defined(__APPLE__)
    s.backend = Backend::CoreAudio;
#endif
    return s;
}

Settings resetPlayback(const Settings& s) {
    Settings reset = newSettings();
    reset.language = s.language;
    reset.closeAction = s.closeAction;
    reset.theme = s.theme;
    reset.accentColor = s.accentColor;
    reset.trayNoticeShown = s.trayNoticeShown;
    reset.firstRunDone = s.firstRunDone;
    reset.hotkeys = s.hotkeys;
    reset.checkUpdates = s.checkUpdates;
    reset.artistPictures = s.artistPictures;
    reset.folderTree = s.folderTree;
    reset.folderGrid = s.folderGrid;
    reset.artistGrid = s.artistGrid;
    reset.composerGrid = s.composerGrid;
    reset.nowPlayingLyrics = s.nowPlayingLyrics;
    reset.waveform = s.waveform;
    reset.trackColumns = s.trackColumns;
    reset.libraryOrder = s.libraryOrder;
    reset.window = s.window;
    reset.discord = s.discord;
    reset.skippedVersion = s.skippedVersion;
    reset.eq.presets = s.eq.presets;
    reset.lastFile = s.lastFile;
    reset.role = s.role;
    reset.controlled = s.controlled;
    reset.followedZone = s.followedZone;
    reset.allowControl = s.allowControl;
    reset.ownName = s.ownName;
    reset.startWithWindowsAsked = s.startWithWindowsAsked;
    return reset;
}

Settings resetInterface(const Settings& s) {
    const Settings defaults;
    Settings reset = s;
    reset.language = defaults.language;
    reset.closeAction = defaults.closeAction;
    reset.theme = defaults.theme;
    reset.accentColor = defaults.accentColor;
    reset.trayNoticeShown = defaults.trayNoticeShown;
    reset.firstRunDone = defaults.firstRunDone;
    reset.hotkeys = defaults.hotkeys;
    reset.checkUpdates = defaults.checkUpdates;
    reset.artistPictures = defaults.artistPictures;
    reset.folderTree = defaults.folderTree;
    reset.folderGrid = defaults.folderGrid;
    reset.artistGrid = defaults.artistGrid;
    reset.composerGrid = defaults.composerGrid;
    reset.nowPlayingLyrics = defaults.nowPlayingLyrics;
    reset.waveform = defaults.waveform;
    reset.trackColumns = defaults.trackColumns;
    reset.libraryOrder = defaults.libraryOrder;
    reset.window = defaults.window;
    reset.discord = defaults.discord;
    reset.startWithWindowsAsked = defaults.startWithWindowsAsked;
    return reset;
}

void copyComputerSettings(const Settings& from, Settings& to) {
    to.language = from.language;
    to.closeAction = from.closeAction;
    to.theme = from.theme;
    to.accentColor = from.accentColor;
    to.trayNoticeShown = from.trayNoticeShown;
    to.firstRunDone = from.firstRunDone;
    to.checkUpdates = from.checkUpdates;
    to.folderTree = from.folderTree;
    to.folderGrid = from.folderGrid;
    to.artistGrid = from.artistGrid;
    to.composerGrid = from.composerGrid;
    to.nowPlayingLyrics = from.nowPlayingLyrics;
    to.trackColumns = from.trackColumns;
    to.libraryOrder = from.libraryOrder;
    to.window = from.window;
    to.discord = from.discord;
    to.skippedVersion = from.skippedVersion;
    to.hotkeys = from.hotkeys;
    to.lastFile = from.lastFile;
    to.role = from.role;
    to.controlled = from.controlled;
    to.followedZone = from.followedZone;
    to.ownName = from.ownName;
}

bool inAnalysisWindow(const WaveformSettings& settings, int minute) {
    if (settings.anyTime) return true;
    if (settings.fromMinute == settings.toMinute) return false;
    if (settings.fromMinute < settings.toMinute) return minute >= settings.fromMinute && minute < settings.toMinute;
    return minute >= settings.fromMinute || minute < settings.toMinute;
}

std::filesystem::path settingsPath() {
    const auto directory = dataDirectory();
    return directory.empty() ? std::filesystem::path{} : directory / L"settings.json";
}

namespace {

constexpr int kOpenAttempts = 10; // 200 ms apart: a backup or antivirus program's hold is often that short

// What is not valid settings, as opposed to a file that cannot be read.
class CorruptSettingsError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// The whole file, read as it is on disk; nothing for a missing file. A file held, locked or refused by its permissions
// is tried again for a moment, then reported as SettingsUnavailableError.
std::optional<std::string> readWhole(const std::filesystem::path& path) {
    for (int attempt = 0;; ++attempt) {
        std::error_code error;
        if (std::ifstream in(path, std::ios::binary); in) {
            std::stringstream ss;
            ss << in.rdbuf();
            auto contents = ss.str();
            if (contents.size() == std::filesystem::file_size(path, error) && !error) return contents;
        } else if (std::filesystem::status(path, error).type() == std::filesystem::file_type::not_found) {
            return std::nullopt;
        }
        if (attempt == kOpenAttempts)
            throw SettingsUnavailableError(utf8Of(path.filename()) + " cannot be read, and was left as it is");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
}

// Nothing for a missing file; throws NewerSettingsError, SettingsUnavailableError for a file that exists and still
// cannot be read after a moment, or CorruptSettingsError for a corrupt file.
std::optional<Settings> readSettings(const std::filesystem::path& path, bool migrate = true) {
    const auto contents = readWhole(path);
    if (!contents) return std::nullopt;
    json parsed;
    Settings settings;
    try {
        parsed = json::parse(*contents);
        if (parsed.is_object() && parsed.contains("schema") && parsed["schema"].is_number_integer() &&
            parsed["schema"].get<int>() > Settings::kSchemaVersion)
            throw NewerSettingsError("settings.json has schema " + std::to_string(parsed["schema"].get<int>()) +
                                     ", newer than this program (" + std::to_string(Settings::kSchemaVersion) + ")");
        settings = fromJson(*contents);
    } catch (const json::exception& e) {
        throw CorruptSettingsError(e.what());
    } catch (const std::invalid_argument& e) {
        throw CorruptSettingsError(e.what());
    }
    const int schema = parsed.value("schema", 0);
    if (migrate && schema < Settings::kSchemaVersion) {
        // The version that wrote it may refuse the migrated file; going back to it would use this copy.
        const auto older = std::filesystem::path(path).concat(".v" + std::to_string(schema) + ".bak");
        if (std::error_code error;
            !std::filesystem::copy_file(path, older, std::filesystem::copy_options::overwrite_existing, error))
            log::warn("settings: could not keep a copy of schema %d (%s)", schema, error.message().c_str());
        try {
            saveSettings(settings, path);
        } catch (const std::exception& e) {
            log::warn("settings: loaded schema %d but could not persist migration (%s)", schema, e.what());
        }
    }
    return settings;
}

void keepAsBad(const std::filesystem::path& path, const std::exception& e) {
    log::warn("settings: corrupt file kept as settings.json.bad (%s)", e.what());
    std::error_code ec;
    std::filesystem::rename(path, std::filesystem::path(path).concat(L".bad"), ec);
}

} // namespace

Settings loadSettings(const std::filesystem::path& path) {
    try {
        return readSettings(path).value_or(newSettings());
    } catch (const CorruptSettingsError& e) {
        keepAsBad(path, e);
        return newSettings();
    }
}

Settings readSettingsForTool(const std::filesystem::path& path) {
    if (path.empty()) return newSettings();
    try {
        return readSettings(path, false).value_or(newSettings());
    } catch (const NewerSettingsError&) {
        throw;
    } catch (const SettingsUnavailableError&) {
        throw;
    } catch (const std::exception& e) {
        log::warn("settings: %s cannot be read, defaults used (%s)", utf8Of(path.filename()).c_str(), e.what());
        return newSettings();
    }
}

Settings openSettings(const std::filesystem::path& path, SettingsRecovery& recovery) {
    recovery = SettingsRecovery::None;
    const auto lastGood = std::filesystem::path(path).concat(L".last-good");
    std::error_code ec;
    try {
        const auto settings = readSettings(path);
        if (settings) std::filesystem::copy_file(path, lastGood, std::filesystem::copy_options::overwrite_existing, ec);
        return settings.value_or(newSettings());
    } catch (const CorruptSettingsError& e) {
        keepAsBad(path, e);
    }
    try {
        if (const auto settings = readSettings(lastGood)) {
            saveSettings(*settings, path);
            recovery = SettingsRecovery::RestoredLastGood;
            log::warn("settings: restored settings.json.last-good");
            return *settings;
        }
    } catch (const CorruptSettingsError& e) {
        log::warn("settings: settings.json.last-good is unusable too (%s)", e.what());
    }
    recovery = SettingsRecovery::Reset;
    return newSettings();
}

void saveSettings(const Settings& s, const std::filesystem::path& path) {
    if (path.empty()) throw std::runtime_error("no data folder to save the settings in");
    auto tmp = std::filesystem::path(path).concat(L".tmp");
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << toJson(s);
        out.close();
        if (!out) throw std::runtime_error("cannot write settings");
    }
    // A virus scanner or the search indexer may hold either file for a moment without letting it be written or replaced.
    const auto patiently = [&tmp](const auto& step, const char* failure) {
        for (int attempt = 0;; ++attempt) {
            const std::optional<platform::SystemError> error = step();
            if (!error) return;
            if (!platform::meansHeldByAnother(*error) || attempt == 100) {
                std::error_code ignored;
                std::filesystem::remove(tmp, ignored);
                throw std::runtime_error(failure);
            }
            platform::sleepForOneTimerWait(std::chrono::milliseconds(20));
        }
    };
    patiently([&tmp] { return platform::flushToDisk(tmp); }, "cannot flush settings");
    // A folder in its place denies the rename as a held file does, but for good.
    if (std::error_code error; std::filesystem::is_directory(path, error)) {
        std::filesystem::remove(tmp, error);
        throw std::runtime_error("cannot replace settings file");
    }
    patiently([&] { return platform::replaceFileOnDisk(tmp, path); }, "cannot replace settings file");
}

} // namespace camel
