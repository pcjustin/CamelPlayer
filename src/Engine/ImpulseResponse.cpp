// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Engine/ImpulseResponse.h"

#include <codecs_abi.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <list>
#include <mutex>
#include <optional>

#include "Common/platform/Paths.h"
#include "Common/settings/Settings.h"
#include "Common/util/Log.h"
#include "Common/util/Zip.h"

namespace camel::audio {
namespace {

constexpr uint32_t kCacheMagic = 0x52495043; // "CPIR"
constexpr size_t kMemoryEntries = 4;

struct Wav {
    uint32_t rate = 0;
    uint32_t channels = 0;
    uint64_t frames = 0;
    std::vector<double> samples; // interleaved
};

int64_t readAt(void* data, uint64_t offset, uint8_t* out, size_t length) {
    const auto& bytes = *static_cast<const std::string*>(data);
    return int64_t(bytes.copy(reinterpret_cast<char*>(out), length, std::min(size_t(offset), bytes.size())));
}

// The .wav in `data`: its format, and its samples when `withSamples`.
std::optional<Wav> readWav(const std::string& data, bool withSamples) {
    const CodecSource source{const_cast<std::string*>(&data), data.size(), &readAt};
    CodecInfo info{};
    info.struct_size = sizeof info;
    size_t read = 0;
    if (codec_impulse(&source, &info, nullptr, 0, &read, nullptr) != CODEC_OK) return std::nullopt;
    Wav wav{info.sample_rate, info.channels, info.total_frames, {}};
    if (withSamples) {
        wav.samples.resize(size_t(wav.frames) * wav.channels);
        if (codec_impulse(&source, &info, wav.samples.data(), wav.samples.size(), &read, nullptr) != CODEC_OK)
            return std::nullopt;
    }
    if (wav.frames == 0) return std::nullopt;
    return wav;
}

// Read in one piece: grown as it is read, a long response was copied again at every doubling.
std::string readFile(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    if (!in) throw ImpulseError(ImpulseProblem::Unreadable, "cannot open " + utf8Of(file));
    const auto size = uint64_t(in.tellg());
    if (size > kMaxImpulseSourceBytes) throw ImpulseError(ImpulseProblem::TooLong, std::to_string(size) + " bytes");
    std::string data(size_t(size), '\0');
    in.seekg(0);
    if (!in.read(data.data(), std::streamsize(data.size())))
        throw ImpulseError(ImpulseProblem::Unreadable, "cannot read " + utf8Of(file));
    return data;
}

uint64_t fnv1a(const std::string& data) {
    uint64_t hash = 0xcbf29ce484222325;
    for (const char c : data) hash = (hash ^ uint8_t(c)) * 0x100000001b3;
    return hash;
}

// The candidate closest to `rate` on a log scale; on a tie the higher one, which loses less when converted down.
uint32_t nearestRate(const std::vector<uint32_t>& rates, uint32_t rate) {
    return *std::ranges::min_element(rates, [&](uint32_t a, uint32_t b) {
        const double da = std::abs(std::log(double(a) / rate)), db = std::abs(std::log(double(b) / rate));
        return da != db ? da < db : a > b;
    });
}

std::filesystem::path cacheFile(uint64_t hash, uint32_t rate) {
    char name[64];
    snprintf(name, sizeof name, "%016llx-%u.ir", static_cast<unsigned long long>(hash), rate);
    return dataDirectory() / L"ir-cache" / name;
}

std::optional<Wav> readCache(const std::filesystem::path& file, uint32_t rate) {
    std::ifstream in(file, std::ios::binary);
    uint32_t header[4] = {};
    uint64_t frames = 0;
    if (!in.read(reinterpret_cast<char*>(header), sizeof header) || !in.read(reinterpret_cast<char*>(&frames), sizeof frames) ||
        header[0] != kCacheMagic || header[1] != rate || (header[2] != 1 && header[2] != 2 && header[2] != 4) || frames == 0 ||
        frames > kMaxImpulseTaps)
        return std::nullopt;
    Wav wav{rate, header[2], frames, std::vector<double>(size_t(frames) * header[2])};
    if (!in.read(reinterpret_cast<char*>(wav.samples.data()), std::streamsize(wav.samples.size() * sizeof(double))))
        return std::nullopt;
    return wav;
}

void writeCache(const std::filesystem::path& file, const Wav& wav, uint32_t sourceRate) {
    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    auto temporary = file;
    temporary += L".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        const uint32_t header[4] = {kCacheMagic, wav.rate, wav.channels, sourceRate};
        out.write(reinterpret_cast<const char*>(header), sizeof header);
        out.write(reinterpret_cast<const char*>(&wav.frames), sizeof wav.frames);
        out.write(reinterpret_cast<const char*>(wav.samples.data()), std::streamsize(wav.samples.size() * sizeof(double)));
        if (!out) {
            log::warn("impulse response: cannot cache %s", utf8Of(file).c_str());
            return;
        }
    }
    std::filesystem::rename(temporary, file, error);
}

// `wav` at `rate` through libsoxr. Silence around the response gives the resampler's ringing room before the first tap
// and after the last, and is trimmed back to where the result reaches -140 dB of its peak, so a response that starts
// at once keeps its level. An impulse response keeps its gain, so its taps scale with the rate change.
Wav resample(const Wav& wav, uint32_t rate) {
    constexpr size_t kPad = 4096;
    const double ratio = double(rate) / wav.rate;
    std::vector<double> padded((size_t(wav.frames) + 2 * kPad) * wav.channels, 0.0);
    std::ranges::copy(wav.samples, padded.begin() + std::ptrdiff_t(kPad * wav.channels));
    const size_t inputFrames = padded.size() / wav.channels;
    const size_t capacity = size_t(std::ceil(double(inputFrames) * ratio)) + 1;
    std::vector<double> out(capacity * wav.channels);
    size_t done = 0;
    if (camel_resample_v1(padded.data(), inputFrames, wav.channels, wav.rate, rate, out.data(), capacity, &done) !=
        CAMEL_ENGINE_OK)
        throw ImpulseError(ImpulseProblem::Unreadable, "cannot convert the rate");
    out.resize(done * wav.channels);
    double peak = 0.0;
    for (const double v : out) peak = std::max(peak, std::abs(v));
    const auto audible = [&](double v) { return std::abs(v) >= peak * 1e-7; };
    const auto first = std::ranges::find_if(out, audible) - out.begin();
    const auto last = out.rend() - std::ranges::find_if(out.rbegin(), out.rend(), audible);
    const size_t begin = size_t(first) / wav.channels, end = (size_t(last) + wav.channels - 1) / wav.channels;
    Wav result{rate, wav.channels, end > begin ? end - begin : 0, {}};
    result.samples.assign(out.begin() + std::ptrdiff_t(begin * wav.channels), out.begin() + std::ptrdiff_t(end * wav.channels));
    for (auto& v : result.samples) v /= ratio;
    if (result.frames == 0) throw ImpulseError(ImpulseProblem::Unreadable, "the response is silent");
    return result;
}

Impulse prepare(const Wav& wav) {
    const CamelImpulseResponseV1 abi{
        sizeof(CamelImpulseResponseV1), CAMEL_ENGINE_ABI_VERSION, wav.channels, wav.rate, wav.frames, wav.samples.data()};
    CamelImpulse* handle = nullptr;
    if (camel_impulse_create_v1(&abi, &handle) != CAMEL_ENGINE_OK || !handle)
        throw ImpulseError(ImpulseProblem::Unreadable, "the response holds values that cannot be used");
    return Impulse(handle, [](CamelImpulse* p) { camel_impulse_destroy_v1(p); });
}

LoadedImpulse load(const std::filesystem::path& file, uint32_t rateHz) {
    const std::string data = readFile(file);
    // The .wav files the source holds, by rate.
    std::vector<std::pair<uint32_t, const std::string*>> sources;
    std::vector<ZipEntry> entries;
    auto extension = utf8Of(file.extension());
    std::ranges::transform(extension, extension.begin(), [](char c) { return char(std::tolower(uint8_t(c))); });
    if (extension == ".zip") {
        try {
            entries = readZip(data);
        } catch (const std::exception& e) {
            throw ImpulseError(ImpulseProblem::Unreadable, e.what());
        }
        for (const auto& entry : entries) {
            auto name = entry.name;
            std::ranges::transform(name, name.begin(), [](char c) { return char(std::tolower(uint8_t(c))); });
            if (entry.directory || !name.ends_with(".wav") || name.find("__macosx") != std::string::npos) continue;
            if (const auto header = readWav(entry.data, false)) sources.emplace_back(header->rate, &entry.data);
        }
    } else if (const auto header = readWav(data, false)) {
        sources.emplace_back(header->rate, &data);
    }
    if (sources.empty()) throw ImpulseError(ImpulseProblem::Unreadable, "no .wav impulse response in the file");
    LoadedImpulse loaded;
    for (const auto& [rate, _] : sources)
        if (std::ranges::find(loaded.info.rates, rate) == loaded.info.rates.end()) loaded.info.rates.push_back(rate);
    std::ranges::sort(loaded.info.rates);
    const uint32_t sourceRate = nearestRate(loaded.info.rates, rateHz);
    const auto chosen = std::ranges::find(sources, sourceRate, &std::pair<uint32_t, const std::string*>::first)->second;
    // Refused by its header before a long file is decoded.
    const auto refuse = [&](const Wav& w) {
        if (w.channels != 1 && w.channels != 2 && w.channels != 4)
            throw ImpulseError(ImpulseProblem::Layout, std::to_string(w.channels) + " channels");
        const auto atRate = uint64_t(std::ceil(double(w.frames) * rateHz / sourceRate));
        if (atRate > kMaxImpulseTaps) throw ImpulseError(ImpulseProblem::TooLong, std::to_string(atRate) + " frames");
    };
    if (const auto header = readWav(*chosen, false)) refuse(*header);
    auto wav = readWav(*chosen, true);
    if (!wav) throw ImpulseError(ImpulseProblem::Unreadable, "the .wav cannot be read");
    refuse(*wav);
    loaded.info.sourceRate = sourceRate;
    loaded.info.channels = wav->channels;
    if (sourceRate != rateHz) {
        loaded.info.converted = true;
        const auto cached = cacheFile(fnv1a(*chosen), rateHz);
        if (auto hit = readCache(cached, rateHz); hit && hit->channels == wav->channels) {
            wav = std::move(hit);
        } else {
            wav = resample(*wav, rateHz);
            if (wav->frames > kMaxImpulseTaps)
                throw ImpulseError(ImpulseProblem::TooLong, std::to_string(wav->frames) + " frames");
            writeCache(cached, *wav, sourceRate);
        }
    }
    loaded.info.frames = wav->frames;
    loaded.impulse = prepare(*wav);
    return loaded;
}

struct MemoryEntry {
    std::filesystem::path file;
    std::filesystem::file_time_type written;
    uintmax_t size = 0;
    uint32_t rate = 0;
    LoadedImpulse loaded;
    std::optional<ImpulseError> refused; // too long or of another layout, which only another file changes
};

} // namespace

LoadedImpulse loadImpulse(const std::filesystem::path& file, uint32_t rateHz) {
    static std::mutex mutex;
    static std::list<MemoryEntry> recent;
    std::error_code error;
    const auto written = std::filesystem::last_write_time(file, error);
    const auto size = std::filesystem::file_size(file, error);
    if (error) throw ImpulseError(ImpulseProblem::Unreadable, "cannot open " + utf8Of(file));
    {
        std::lock_guard lock(mutex);
        const auto hit = std::ranges::find_if(recent, [&](const MemoryEntry& e) {
            return e.file == file && e.written == written && e.size == size && e.rate == rateHz;
        });
        if (hit != recent.end()) {
            recent.splice(recent.begin(), recent, hit);
            if (hit->refused) throw *hit->refused;
            return hit->loaded;
        }
    }
    MemoryEntry entry{file, written, size, rateHz, {}, std::nullopt};
    try {
        entry.loaded = load(file, rateHz);
    } catch (const ImpulseError& e) {
        if (e.problem() == ImpulseProblem::Unreadable) throw;
        entry.refused = e;
    } catch (const std::bad_alloc&) {
        // More than this computer can hold leaves convolution off, as a response too long does.
        entry.refused = ImpulseError(ImpulseProblem::TooLong, "too large to load");
    }
    std::lock_guard lock(mutex);
    recent.push_front(entry);
    if (recent.size() > kMemoryEntries) recent.pop_back();
    if (entry.refused) throw *entry.refused;
    return entry.loaded;
}

} // namespace camel::audio
