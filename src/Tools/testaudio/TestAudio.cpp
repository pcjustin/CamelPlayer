// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Tools/testaudio/TestAudio.h"

#define FLAC__NO_DLL
#include <FLAC/stream_decoder.h>
#include <FLAC/stream_encoder.h>

#include <sndfile.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <numbers>
#include <stdexcept>

#include "Common/platform/Files.h"
#include "Common/platform/Paths.h"

namespace camel::audio::testaudio {

std::vector<GenSpec> standardMatrix(double seconds) {
    return {
        {"16-44.1k", 44100, 16, 2, seconds}, {"16-48k", 48000, 16, 2, seconds},     {"24-96k", 96000, 24, 2, seconds},
        {"24-192k", 192000, 24, 2, seconds}, {"24-352.8k", 352800, 24, 2, seconds}, {"24-384k", 384000, 24, 2, seconds},
        {"24-768k", 768000, 24, 2, seconds},
    };
}

std::vector<int32_t> makeSignal(const GenSpec& spec) {
    if (!spec.sampleRate || !spec.channels || spec.channels > 8 || spec.bits < 4 || spec.bits > 32 ||
        !std::isfinite(spec.seconds) || spec.seconds < 0 || !std::isfinite(spec.toneDb))
        throw std::invalid_argument("invalid test signal parameters");
    const double sampleCount = spec.seconds * spec.sampleRate * spec.channels;
    if (!std::isfinite(sampleCount) || sampleCount >= double(std::numeric_limits<size_t>::max()) / sizeof(int32_t))
        throw std::length_error("test signal is too large");
    const auto frames = uint64_t(spec.seconds * spec.sampleRate);
    std::vector<int32_t> out(size_t(frames * spec.channels));
    const double full = std::ldexp(1.0, int(spec.bits) - 1) - 1.0;
    uint64_t lcg = 0x9E3779B97F4A7C15ull ^ (uint64_t(spec.sampleRate) << 8) ^ spec.bits;
    for (uint64_t i = 0; i < frames; i++) {
        for (uint32_t c = 0; c < spec.channels; c++) {
            lcg = lcg * 6364136223846793005ull + 1442695040888963407ull;
            const double noise = double(int64_t(lcg >> 11) - (int64_t(1) << 52)) / double(int64_t(1) << 52);
            const double t = double(i) / spec.sampleRate;
            if (spec.toneDb < 0) {
                const double ramp = std::min(1.0, double(i) / (0.05 * spec.sampleRate));
                const double a = std::pow(10.0, spec.toneDb / 20.0) * ramp;
                out[size_t(i * spec.channels + c)] =
                    int32_t(std::llround(a * full * std::sin(2 * std::numbers::pi * 440.0 * double(i) / spec.sampleRate)));
                continue;
            }
            double v = 0.6 * std::sin(2 * std::numbers::pi * (997.0 + 110.0 * c) * t) + 0.3 * noise;
            if (i % 50000 == 7) v = (c ? -1.0 : 1.0); // touch both extremes now and then
            int64_t s = std::llround(v * full);
            const int64_t lo = -(int64_t(1) << (spec.bits - 1)), hi = (int64_t(1) << (spec.bits - 1)) - 1;
            out[size_t(i * spec.channels + c)] = int32_t(std::clamp(s, lo, hi));
        }
    }
    return out;
}

void writeFlacSamples(const std::filesystem::path& path, const std::vector<int32_t>& samples, uint32_t sampleRate, uint32_t bits,
                      uint32_t channels) {
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path());
    FLAC__StreamEncoder* enc = FLAC__stream_encoder_new();
    if (!enc) throw std::runtime_error("FLAC__stream_encoder_new failed");
    FLAC__stream_encoder_set_channels(enc, channels);
    FLAC__stream_encoder_set_bits_per_sample(enc, bits);
    FLAC__stream_encoder_set_sample_rate(enc, sampleRate);
    FLAC__stream_encoder_set_streamable_subset(enc, false); // rates above 48 kHz with large blocks are outside the subset
    FLAC__stream_encoder_set_compression_level(enc, 5);
    FLAC__stream_encoder_set_total_samples_estimate(enc, samples.size() / channels);
    std::FILE* f = platform::openToWriteAnew(path);
    if (!f) {
        FLAC__stream_encoder_delete(enc);
        throw std::runtime_error("cannot create " + utf8Of(path));
    }
    // init_FILE takes ownership of `f`
    if (FLAC__stream_encoder_init_FILE(enc, f, nullptr, nullptr) != FLAC__STREAM_ENCODER_INIT_STATUS_OK) {
        FLAC__stream_encoder_delete(enc);
        throw std::runtime_error("FLAC encoder init failed");
    }
    const size_t chunk = 4096;
    const size_t frames = samples.size() / channels;
    bool ok = true;
    for (size_t at = 0; at < frames && ok; at += chunk) {
        size_t n = std::min(chunk, frames - at);
        ok = FLAC__stream_encoder_process_interleaved(enc, samples.data() + at * channels, unsigned(n));
    }
    std::string state = FLAC__stream_encoder_get_resolved_state_string(enc);
    ok = FLAC__stream_encoder_finish(enc) && ok;
    FLAC__stream_encoder_delete(enc);
    if (!ok) throw std::runtime_error("FLAC encoding failed: " + state);
}

void writeFlac(const std::filesystem::path& path, const GenSpec& spec) {
    writeFlacSamples(path, makeSignal(spec), spec.sampleRate, spec.bits, spec.channels);
    if (!spec.md5) { // libFLAC has no public switch for this; zero the STREAMINFO MD5 (bytes 26..41) like encoders that skip it
        std::fstream io(path, std::ios::in | std::ios::out | std::ios::binary);
        const char zeros[16] = {};
        io.seekp(26);
        io.write(zeros, 16);
    }
}

static std::vector<char> readAll(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read test audio input");
    return std::vector<char>(std::istreambuf_iterator<char>(in), {});
}

static void writeAll(const std::filesystem::path& p, const char* data, size_t n) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(data, std::streamsize(n));
    out.flush();
    if (!out) throw std::runtime_error("cannot write test audio output");
}

namespace {

void putLe(std::string& out, uint64_t value, int bytes) {
    for (int i = 0; i < bytes; i++) out += char((value >> (8 * i)) & 0xFF);
}

void putBe(std::string& out, uint64_t value, int bytes) {
    for (int i = bytes - 1; i >= 0; i--) out += char((value >> (8 * i)) & 0xFF);
}

void checkPcm(const std::vector<int32_t>& samples, uint32_t bits, uint32_t channels) {
    if (!channels || bits < 8 || bits > 32 || bits % 8 || samples.size() % channels)
        throw std::invalid_argument("invalid PCM test file parameters");
}

} // namespace

void writeWav(const std::filesystem::path& path, const std::vector<int32_t>& samples, uint32_t sampleRate, uint32_t bits,
              uint32_t channels, bool float32) {
    checkPcm(samples, bits, channels);
    const uint32_t bytes = float32 ? 4 : bits / 8;
    std::string data;
    data.reserve(samples.size() * bytes);
    for (const int32_t s : samples) {
        if (float32) {
            const auto f = float(std::ldexp(double(s), -int(bits - 1)));
            uint32_t raw = 0;
            std::memcpy(&raw, &f, sizeof raw);
            putLe(data, raw, 4);
        } else {
            putLe(data, bits == 8 ? uint32_t(s + 128) : uint32_t(s), int(bytes)); // 8-bit WAV is unsigned
        }
    }
    std::string file = "RIFF";
    putLe(file, 4 + 24 + 8 + data.size(), 4);
    file += "WAVEfmt ";
    putLe(file, 16, 4);
    putLe(file, float32 ? 3 : 1, 2);
    putLe(file, channels, 2);
    putLe(file, sampleRate, 4);
    putLe(file, uint64_t(sampleRate) * channels * bytes, 4);
    putLe(file, uint64_t(channels) * bytes, 2);
    putLe(file, uint64_t(bytes) * 8, 2);
    file += "data";
    putLe(file, data.size(), 4);
    writeAll(path, (file + data).data(), file.size() + data.size());
}

void writeAiff(const std::filesystem::path& path, const std::vector<int32_t>& samples, uint32_t sampleRate, uint32_t bits,
               uint32_t channels) {
    checkPcm(samples, bits, channels);
    std::string data;
    data.reserve(samples.size() * (bits / 8));
    for (const int32_t s : samples) putBe(data, uint32_t(s), int(bits / 8));
    std::string comm;
    putBe(comm, channels, 2);
    putBe(comm, samples.size() / channels, 4);
    putBe(comm, bits, 2);
    // 80-bit IEEE extended sample rate: sign/exponent, then a 64-bit mantissa with an explicit integer bit.
    int exponent = 0;
    while ((uint64_t(sampleRate) >> (exponent + 1)) != 0) exponent++;
    putBe(comm, 16383 + exponent, 2);
    putBe(comm, uint64_t(sampleRate) << (63 - exponent), 8);
    std::string file = "FORM";
    putBe(file, 4 + 8 + comm.size() + 8 + 8 + data.size(), 4);
    file += "AIFFCOMM";
    putBe(file, comm.size(), 4);
    file += comm + "SSND";
    putBe(file, 8 + data.size(), 4);
    putBe(file, 0, 8); // offset, block size
    writeAll(path, (file + data).data(), file.size() + data.size());
}

namespace {

struct MemoryFile {
    std::vector<char> bytes;
    sf_count_t position = 0;
};

sf_count_t memorySize(void* user) {
    return sf_count_t(static_cast<MemoryFile*>(user)->bytes.size());
}

sf_count_t seekInMemory(sf_count_t offset, int origin, void* user) {
    auto& file = *static_cast<MemoryFile*>(user);
    const sf_count_t from = origin == SEEK_CUR ? file.position : origin == SEEK_END ? memorySize(user) : 0;
    file.position = from + offset;
    return file.position;
}

sf_count_t readMemory(void* to, sf_count_t size, void* user) {
    auto& file = *static_cast<MemoryFile*>(user);
    const sf_count_t count = std::clamp<sf_count_t>(memorySize(user) - file.position, 0, size);
    if (count > 0) std::memcpy(to, file.bytes.data() + file.position, size_t(count));
    file.position += count;
    return count;
}

sf_count_t writeMemory(const void* from, sf_count_t size, void* user) {
    auto& file = *static_cast<MemoryFile*>(user);
    if (size <= 0) return 0;
    file.bytes.resize(std::max(file.bytes.size(), size_t(file.position + size)));
    std::memcpy(file.bytes.data() + file.position, from, size_t(size));
    file.position += size;
    return size;
}

sf_count_t positionInMemory(void* user) {
    return static_cast<MemoryFile*>(user)->position;
}

} // namespace

void writeAdpcm(const std::filesystem::path& path, const std::vector<int32_t>& samples, uint32_t sampleRate, uint32_t channels,
                bool microsoft) {
    SF_INFO info{};
    info.samplerate = int(sampleRate);
    info.channels = int(channels);
    info.format = SF_FORMAT_WAV | (microsoft ? SF_FORMAT_MS_ADPCM : SF_FORMAT_IMA_ADPCM);
    MemoryFile memory;
    SF_VIRTUAL_IO io{memorySize, seekInMemory, readMemory, writeMemory, positionInMemory};
    SNDFILE* file = sf_open_virtual(&io, SFM_WRITE, &info, &memory);
    if (!file) throw std::runtime_error(std::string("ADPCM test file: ") + sf_strerror(nullptr));
    const std::vector<short> pcm(samples.begin(), samples.end());
    const auto frames = sf_count_t(pcm.size() / channels);
    const sf_count_t written = sf_writef_short(file, pcm.data(), frames);
    sf_close(file);
    if (written != frames) throw std::runtime_error("ADPCM test file: short write");
    writeAll(path, memory.bytes.data(), memory.bytes.size());
}

void writeCorrupted(const std::filesystem::path& src, const std::filesystem::path& dst, double fraction) {
    if (!std::isfinite(fraction) || fraction < 0 || fraction > 1) throw std::invalid_argument("invalid corruption fraction");
    auto b = readAll(src);
    size_t at = std::max<size_t>(8192, size_t(static_cast<double>(b.size()) * fraction));
    if (at < b.size()) b[at] = char(b[at] ^ 0x5A);
    writeAll(dst, b.data(), b.size());
}

void writeTruncated(const std::filesystem::path& src, const std::filesystem::path& dst, double fraction) {
    if (!std::isfinite(fraction) || fraction < 0 || fraction > 1) throw std::invalid_argument("invalid truncation fraction");
    auto b = readAll(src);
    writeAll(dst, b.data(), size_t(static_cast<double>(b.size()) * fraction));
}

std::vector<std::filesystem::path> generateAll(const std::filesystem::path& dir, double seconds) {
    std::vector<std::filesystem::path> out;
    for (const auto& spec : standardMatrix(seconds)) {
        auto p = dir / (spec.name + ".flac");
        writeFlac(p, spec);
        out.push_back(p);
    }
    GenSpec noMd5{"no-md5-24-96k", 96000, 24, 2, seconds, false};
    out.push_back(dir / (noMd5.name + ".flac"));
    writeFlac(out.back(), noMd5);
    const auto base = dir / "24-96k.flac";
    out.push_back(dir / "damaged-24-96k.flac");
    writeCorrupted(base, out.back());
    out.push_back(dir / "truncated-24-96k.flac");
    writeTruncated(base, out.back());
    return out;
}

namespace {

struct RefState {
    ReferenceDecode* out;
    bool errorSeen = false;
};

FLAC__StreamDecoderWriteStatus onWrite(const FLAC__StreamDecoder*, const FLAC__Frame* frame, const FLAC__int32* const buffer[],
                                       void* user) {
    auto* st = static_cast<RefState*>(user);
    const unsigned ch = frame->header.channels, n = frame->header.blocksize;
    auto& v = st->out->samples;
    size_t at = v.size();
    // No exception may cross libFLAC's C frames: a failure ends the decode through libFLAC's own status.
    try {
        v.resize(at + size_t(n) * ch);
    } catch (const std::exception& e) {
        if (!st->errorSeen) st->out->error = std::string("reference decode: ") + e.what();
        st->errorSeen = true;
        return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    }
    for (unsigned i = 0; i < n; i++)
        for (unsigned c = 0; c < ch; c++) v[at + size_t(i) * ch + c] = buffer[c][i];
    return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
}

void onMetadata(const FLAC__StreamDecoder*, const FLAC__StreamMetadata* m, void* user) {
    if (m->type != FLAC__METADATA_TYPE_STREAMINFO) return;
    auto& in = static_cast<RefState*>(user)->out->info;
    in.sampleRate = m->data.stream_info.sample_rate;
    in.channels = m->data.stream_info.channels;
    in.bitsPerSample = m->data.stream_info.bits_per_sample;
    in.totalFrames = m->data.stream_info.total_samples;
    std::array<uint8_t, 16> md5;
    std::copy(m->data.stream_info.md5sum, m->data.stream_info.md5sum + 16, md5.begin());
    if (std::any_of(md5.begin(), md5.end(), [](uint8_t x) { return x; })) in.md5 = md5;
    // STREAMINFO's count is not checked: reserve only what a real decode could hold, and never throw into libFLAC.
    constexpr uint64_t kMaxReservedSamples = uint64_t(1) << 28;
    const uint64_t declared = in.totalFrames * in.channels;
    if (declared <= kMaxReservedSamples) {
        try {
            static_cast<RefState*>(user)->out->samples.reserve(size_t(declared));
        } catch (const std::exception&) {
            // the decode grows the vector as it goes
        }
    }
}

void onError(const FLAC__StreamDecoder*, FLAC__StreamDecoderErrorStatus s, void* user) {
    auto* st = static_cast<RefState*>(user);
    // Bytes after the last frame, once STREAMINFO's count is decoded, are not audio.
    const auto& in = st->out->info;
    if (in.totalFrames && in.channels && st->out->samples.size() / in.channels >= in.totalFrames) return;
    if (!st->errorSeen) st->out->error = FLAC__StreamDecoderErrorStatusString[s];
    st->errorSeen = true;
}

} // namespace

ReferenceDecode referenceDecode(const std::filesystem::path& path) {
    ReferenceDecode out;
    RefState st{&out};
    FLAC__StreamDecoder* dec = FLAC__stream_decoder_new();
    FLAC__stream_decoder_set_md5_checking(dec, true);
    std::FILE* f = platform::openToRead(path);
    if (!f) {
        FLAC__stream_decoder_delete(dec);
        out.error = "cannot open file";
        return out;
    }
    if (FLAC__stream_decoder_init_FILE(dec, f, onWrite, onMetadata, onError, &st) != FLAC__STREAM_DECODER_INIT_STATUS_OK) {
        FLAC__stream_decoder_delete(dec);
        out.error = "decoder init failed";
        return out;
    }
    if (!FLAC__stream_decoder_process_until_end_of_stream(dec) && out.error.empty())
        out.error = FLAC__stream_decoder_get_resolved_state_string(dec);
    if (out.error.empty() && out.info.totalFrames && out.samples.size() / std::max(1u, out.info.channels) != out.info.totalFrames)
        out.error = "stream ended early";
    out.md5Checked = out.info.md5.has_value() && out.error.empty();
    out.md5Ok = FLAC__stream_decoder_finish(dec) != 0 && out.md5Checked; // finish() returns false on MD5 mismatch
    FLAC__stream_decoder_delete(dec);
    return out;
}

} // namespace camel::audio::testaudio
