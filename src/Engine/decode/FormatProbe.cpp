// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Engine/decode/FormatProbe.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>

#include "Common/AudioTypes.h"
#include "Common/DecoderRegistry.h"
#include "Common/TrackPart.h"
#include "Common/platform/FileHandle.h"
#include "Common/platform/Files.h"
#include "Common/platform/Paths.h"
#include "Engine/decode/DecoderImpl.h"
#include "Engine/decode/Id3Tags.h"

namespace camel::audio {
namespace {

class File {
public:
    explicit File(const std::filesystem::path& path) : file_(platform::pathOfAnyLength(path), platform::OpenFor::Reading) {
        const auto size = file_.size();
        if (!size) throw Error(ErrorCode::FileOpen, "cannot open " + utf8Of(path));
        size_ = *size;
    }

    uint64_t size() const { return size_; }
    bool readAt(uint64_t offset, void* buffer, size_t length) const {
        if (offset > size_ || length > size_ - offset) return false;
        return file_.readAt(offset, buffer, length) == length;
    }

private:
    platform::FileHandle file_;
    uint64_t size_ = 0;
};

uint32_t be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

bool tagIs(const uint8_t* p, const char* tag) {
    return std::memcmp(p, tag, 4) == 0;
}

[[noreturn]] void unsupported(const std::string& detail) {
    throw Error(ErrorCode::UnsupportedStream, detail);
}

uint64_t afterTags(const File& f) {
    return afterId3Tags([&](uint64_t at, uint8_t* header) { return f.readAt(at, header, 10); });
}

bool frameSync(const uint8_t* h) {
    return h[0] == 0xFF && (h[1] & 0xE0) == 0xE0;
}

// The length of the MPEG audio frame (layer I, II or III) whose header starts at `h`; 0 for anything else.
uint32_t mpegFrameLength(const uint8_t* h) {
    static constexpr uint16_t kBitrates[2][3][15] = {// kbit/s: MPEG-1, then MPEG-2 and 2.5; layers I to III
                                                     {{0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448},
                                                      {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384},
                                                      {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320}},
                                                     {{0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256},
                                                      {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160},
                                                      {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}}};
    static constexpr uint32_t kRates[3] = {44100, 48000, 32000};
    const unsigned version = (h[1] >> 3) & 3, layerBits = (h[1] >> 1) & 3, bitrateIndex = h[2] >> 4, rateIndex = (h[2] >> 2) & 3;
    if (!frameSync(h) || version == 1 || layerBits == 0 || bitrateIndex == 0 || bitrateIndex == 15 || rateIndex == 3) return 0;
    const bool mpeg1 = version == 3;
    const unsigned layer = 4 - layerBits;
    const uint32_t bitrate = kBitrates[mpeg1 ? 0 : 1][layer - 1][bitrateIndex] * 1000u;
    const uint32_t rate = kRates[rateIndex] >> (mpeg1 ? 0 : version == 2 ? 1 : 2);
    const uint32_t padding = (h[2] >> 1) & 1;
    if (layer == 1) return (12 * bitrate / rate + padding) * 4;
    return (layer == 3 && !mpeg1 ? 72 : 144) * bitrate / rate + padding;
}

// MPEG audio that padding or other data separates from the tags before it: the first frame header within 64 KiB
// that the next frame's header confirms (same version, layer and sampling rate).
std::optional<uint64_t> confirmedMpegFrame(const File& f, uint64_t pos) {
    constexpr size_t kSearch = size_t(64) * 1024, kLongestFrame = 2881;
    if (pos >= f.size()) return std::nullopt;
    std::string window(size_t(std::min<uint64_t>(kSearch + kLongestFrame + 4, f.size() - pos)), '\0');
    if (!f.readAt(pos, window.data(), window.size())) return std::nullopt;
    const auto* b = reinterpret_cast<const uint8_t*>(window.data());
    for (size_t at = 0; at < kSearch && at + 4 <= window.size(); at++) {
        const uint32_t length = mpegFrameLength(b + at);
        if (!length || at + length + 4 > window.size()) continue;
        const uint8_t* next = b + at + length;
        if (mpegFrameLength(next) && (next[1] & 0xFE) == (b[at + 1] & 0xFE) && (next[2] & 0x0C) == (b[at + 2] & 0x0C))
            return pos + at;
    }
    return std::nullopt;
}

uint64_t mpegStart(const File& f) {
    const uint64_t pos = afterTags(f);
    uint8_t h[4];
    if (!pos || (f.readAt(pos, h, sizeof h) && frameSync(h))) return pos;
    return confirmedMpegFrame(f, pos).value_or(pos);
}

struct Box {
    uint64_t start = 0, end = 0; // payload range
    char type[5] = {};
};

// Finds the first child box of `type` within [begin, end).
std::optional<Box> findBox(const File& f, uint64_t begin, uint64_t end, const char* type) {
    uint64_t pos = begin;
    while (end - pos >= 8) {
        uint8_t h[16];
        if (!f.readAt(pos, h, 8)) return std::nullopt;
        uint64_t size = be32(h);
        uint64_t header = 8;
        if (size == 1) {
            if (!f.readAt(pos + 8, h + 8, 8)) return std::nullopt;
            size = (uint64_t(be32(h + 8)) << 32) | be32(h + 12);
            header = 16;
        } else if (size == 0) {
            size = end - pos;
        }
        if (size < header || size > end - pos) return std::nullopt;
        if (tagIs(h + 4, type)) {
            Box box{pos + header, pos + size};
            std::memcpy(box.type, h + 4, 4);
            return box;
        }
        pos += size;
    }
    return std::nullopt;
}

} // namespace

AudioFormat probeFormat(const std::filesystem::path& path) {
    if (const auto part = trackPart(path)) return probeFormat(part->file);
    static std::once_flag once;
    std::call_once(once, [] {
        decoderRegistry().addProbe({"builtin", [](const std::filesystem::path& p) -> std::optional<std::string> {
                                        const auto format = formatByContent(p);
                                        return format ? std::optional<std::string>(formatId(*format)) : std::nullopt;
                                    }});
    });
    for (const auto& probe : decoderRegistry().probes())
        if (const auto id = probe.identify(path)) {
            AudioFormat format{};
            if (formatFromId(*id, format)) return format;
            unsupported("format " + *id + " has no player support yet");
        }
    unsupported("unrecognized audio format");
}

namespace {

uint64_t be64(const uint8_t* p) {
    return (uint64_t(be32(p)) << 32) | be32(p + 4);
}

// The timescale of an mvhd or mdhd full box.
std::optional<uint64_t> timescale(const File& f, const Box& box) {
    uint8_t h[24];
    if (!f.readAt(box.start, h, sizeof h)) return std::nullopt;
    const uint64_t scale = be32(h + (h[0] == 1 ? 20 : 12));
    return scale ? std::optional(scale) : std::nullopt;
}

uint64_t rescale(uint64_t value, uint64_t to, uint64_t from) {
    return (value * to + from / 2) / from;
}

// The single nonempty edit of an audio track: its media start (encoder delay) and duration in movie time.
std::optional<EncoderTrim> editTrim(const File& f, const Box& moov, const Box& trak, const Box& mdia, uint32_t sampleRate) {
    const auto mvhd = findBox(f, moov.start, moov.end, "mvhd");
    const auto mdhd = findBox(f, mdia.start, mdia.end, "mdhd");
    const auto edts = findBox(f, trak.start, trak.end, "edts");
    const auto elst = edts ? findBox(f, edts->start, edts->end, "elst") : std::nullopt;
    if (!mvhd || !mdhd || !elst) return std::nullopt;
    const auto movieScale = timescale(f, *mvhd), mediaScale = timescale(f, *mdhd);
    uint8_t h[8];
    if (!movieScale || !mediaScale || !f.readAt(elst->start, h, sizeof h)) return std::nullopt;
    const bool wide = h[0] == 1;
    const size_t entrySize = wide ? 20 : 12;
    // A count past the box has only the edits the box holds: what follows it is no edit.
    const uint64_t room = elst->end - elst->start > 8 ? (elst->end - elst->start - 8) / entrySize : 0;
    const uint64_t count = std::min<uint64_t>(be32(h + 4), room);
    std::optional<EncoderTrim> trim;
    for (uint64_t i = 0; i < count; i++) {
        uint8_t e[20];
        if (!f.readAt(elst->start + 8 + i * entrySize, e, entrySize)) return std::nullopt;
        const uint64_t duration = wide ? be64(e) : be32(e);
        const int64_t mediaTime = wide ? int64_t(be64(e + 8)) : int64_t(int32_t(be32(e + 4)));
        if (mediaTime == -1) continue; // an empty edit inserts silence; there is nothing to trim in it
        if (trim || mediaTime < 0) return std::nullopt;
        // A 64-bit time past what the rescale holds is no trim to keep.
        const auto fits = [&](uint64_t value, uint64_t from) { return value <= (UINT64_MAX - from / 2) / sampleRate; };
        if (!fits(uint64_t(mediaTime), *mediaScale) || !fits(duration, *movieScale)) return std::nullopt;
        trim = EncoderTrim{rescale(uint64_t(mediaTime), sampleRate, *mediaScale), rescale(duration, sampleRate, *movieScale)};
    }
    return trim;
}

// iTunes' gapless tag: hex fields " 0 priming padding length ...", in samples.
std::optional<EncoderTrim> itunesTrim(const File& f, const Box& moov) {
    const auto udta = findBox(f, moov.start, moov.end, "udta");
    const auto meta = udta ? findBox(f, udta->start, udta->end, "meta") : std::nullopt;
    const auto ilst = meta ? findBox(f, meta->start + 4, meta->end, "ilst") : std::nullopt; // meta is a full box
    if (!ilst) return std::nullopt;
    for (uint64_t pos = ilst->start;;) {
        const auto item = findBox(f, pos, ilst->end, "----");
        if (!item) return std::nullopt;
        pos = item->end;
        const auto name = findBox(f, item->start, item->end, "name");
        const auto data = findBox(f, item->start, item->end, "data");
        if (!name || !data || name->end - name->start != 4 + 8 || data->end - data->start > 512) continue;
        char key[8];
        if (!f.readAt(name->start + 4, key, sizeof key) || std::memcmp(key, "iTunSMPB", 8) != 0) continue;
        std::string text(size_t(data->end - data->start), '\0');
        if (text.size() <= 8 || !f.readAt(data->start, text.data(), text.size())) return std::nullopt;
        std::istringstream fields(text.substr(8));
        uint64_t zero = 0, priming = 0, padding = 0, length = 0;
        if (!(fields >> std::hex >> zero >> priming >> padding >> length) || !length) return std::nullopt;
        return EncoderTrim{priming, length};
    }
}

} // namespace

namespace {

// The parts of an MP3's start, each from the first frame at `start`.
bool lengthDeclaredAt(const File& f, uint64_t start) {
    uint8_t h[10] = {};
    if (!f.readAt(0, h, sizeof h)) return false;
    if (tagIs(h + 4, "ftyp")) return true;
    // The first MPEG frame carries the header after its side information (at most 32 bytes in).
    uint8_t frame[4 + 32 + 4] = {};
    if (!f.readAt(start, frame, sizeof frame) || !frameSync(frame)) return false;
    for (size_t i = 4; i + 4 <= sizeof frame; i++)
        if (tagIs(frame + i, "Xing") || tagIs(frame + i, "Info")) return true;
    return false;
}

uint64_t vbriSamplesAt(const File& f, uint64_t start) {
    // The VBRI frame follows the header and 32 bytes of side information: version, delay, quality, bytes, frames.
    uint8_t frame[36 + 18] = {};
    if (!f.readAt(start, frame, sizeof frame) || !frameSync(frame) || !tagIs(frame + 36, "VBRI")) return 0;
    const bool mpeg1 = ((frame[1] >> 3) & 3) == 3;
    const uint32_t frames = be32(frame + 36 + 14); // the VBRI frame counts itself
    return uint64_t(frames ? frames - 1 : 0) * (mpeg1 ? 1152 : 576);
}

uint64_t soundStartAt(const File& f, uint64_t start) {
    uint8_t frame[40] = {};
    if (!f.readAt(start, frame, sizeof frame) || !tagIs(frame + 36, "VBRI")) return start;
    return start + mpegFrameLength(frame);
}

} // namespace

bool lossyLengthDeclared(const std::filesystem::path& path) {
    const File f(path);
    return lengthDeclaredAt(f, mpegStart(f));
}

uint64_t vbriSamples(const std::filesystem::path& path) {
    const File f(path);
    return vbriSamplesAt(f, mpegStart(f));
}

std::optional<XingToc> xingToc(const std::filesystem::path& path) {
    const File f(path);
    // The tag follows the side information (at most 32 bytes in): flags, then frames, bytes and the table as flagged.
    uint8_t frame[4 + 32 + 8 + 8 + 100] = {};
    const uint64_t start = mpegStart(f);
    if (!f.readAt(start, frame, sizeof frame) || !frameSync(frame)) return std::nullopt;
    for (size_t i = 4; i <= 36; i++) {
        if (!tagIs(frame + i, "Xing")) continue;
        if ((be32(frame + i + 4) & 7) != 7) return std::nullopt;
        XingToc xing;
        xing.at = start;
        xing.frames = be32(frame + i + 8);
        xing.bytes = be32(frame + i + 12);
        std::copy_n(frame + i + 16, xing.toc.size(), xing.toc.begin());
        if (!xing.frames || !xing.bytes) return std::nullopt;
        return xing;
    }
    return std::nullopt;
}

double XingToc::byteShare(double share) const {
    const double percent = std::min(99.999, 100.0 * share);
    const auto entry = size_t(percent);
    const double from = toc[entry];
    const double to = entry + 1 < toc.size() ? toc[entry + 1] : 256.0;
    return (from + (to - from) * (percent - double(entry))) / 256.0;
}

namespace {

// The four bytes at each of `offsets`, zeros where the file has none. Read all at once: one at a time, each was a round
// trip on a share, about a third of a second for a VBRI table on the NAS.
std::vector<std::array<uint8_t, 4>> headersAt(const std::filesystem::path& path, const std::vector<uint64_t>& offsets) {
    std::vector<std::array<uint8_t, 4>> headers(offsets.size());
    std::vector<platform::FilePiece> pieces;
    pieces.reserve(offsets.size());
    for (size_t i = 0; i < offsets.size(); i++) pieces.push_back({offsets[i], headers[i]});
    platform::readPiecesAtOnce(path, pieces);
    for (size_t i = 0; i < pieces.size(); i++)
        if (!pieces[i].readWhole) headers[i] = {};
    return headers;
}

} // namespace

std::optional<VbriIndex> vbriIndex(const std::filesystem::path& path) {
    const File f(path);
    const uint64_t start = mpegStart(f);
    // After "VBRI": version, delay, quality, bytes, frames, then the table's entries, their scale, size and frames each.
    uint8_t head[36 + 26] = {};
    if (!f.readAt(start, head, sizeof head) || !frameSync(head) || !tagIs(head + 36, "VBRI")) return std::nullopt;
    const auto be16 = [](const uint8_t* p) { return uint32_t(p[0]) << 8 | p[1]; };
    const uint32_t entries = be16(head + 54), scale = be16(head + 56), size = be16(head + 58), step = be16(head + 60);
    if (!entries || !scale || !size || size > 4 || !step) return std::nullopt;
    std::vector<uint8_t> table(size_t(entries) * size);
    if (!f.readAt(start + sizeof head, table.data(), table.size())) return std::nullopt;
    std::vector<uint64_t> runs{start}; // where each run's first frame starts
    for (uint32_t e = 0; e < entries; e++) {
        uint64_t bytes = 0;
        for (uint32_t b = 0; b < size; b++) bytes = bytes << 8 | table[size_t(e) * size + b];
        runs.push_back(runs.back() + bytes * scale);
    }
    const auto headers = headersAt(path, runs);
    VbriIndex index{step, {}};
    for (size_t e = 0; e < runs.size(); e++) {
        const uint32_t length = mpegFrameLength(headers[e].data());
        if (!length) break;
        index.offsets.push_back(runs[e] + length);
    }
    if (index.offsets.size() < 2) return std::nullopt;
    return index;
}

namespace {
uint64_t soundEnd(const File& f) {
    uint64_t end = f.size();
    uint8_t tag[32] = {};
    if (end >= 128 && f.readAt(end - 128, tag, 3) && tagIs(tag, "TAG")) end -= 128;
    // An APEv2 footer: its size counts the items and the footer, and a flag tells of a header before them.
    if (end >= 32 && f.readAt(end - 32, tag, sizeof tag) && std::memcmp(tag, "APETAGEX", 8) == 0) {
        const auto le32 = [](const uint8_t* p) {
            return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
        };
        const uint64_t size = uint64_t(le32(tag + 12)) + ((le32(tag + 20) & 0x80000000u) ? 32 : 0);
        if (size <= end) end -= size;
    }
    return end;
}
} // namespace

uint64_t headerlessSamples(const std::filesystem::path& path) {
    const File f(path);
    const uint64_t start = mpegStart(f), end = soundEnd(f);
    if (end <= start) return 0;
    struct Walk {
        uint64_t frames = 0, bytes = 0;
        uint32_t samples = 0; // a frame's
        bool varies = false;
    };
    // The frames of `length` bytes at `at`, from the first one the next frame's header confirms.
    const auto walk = [&](uint64_t at, size_t length) {
        Walk w;
        std::vector<uint8_t> window(size_t(std::min<uint64_t>(length, end - at)));
        if (window.size() < 8 || !f.readAt(at, window.data(), window.size())) return w;
        size_t i = 0;
        for (; i + 8 <= window.size(); i++) {
            const uint32_t n = mpegFrameLength(window.data() + i);
            if (n && i + n + 4 <= window.size() && mpegFrameLength(window.data() + i + n)) break;
        }
        int first = -1;
        while (i + 4 <= window.size()) {
            const uint8_t* h = window.data() + i;
            const uint32_t n = mpegFrameLength(h);
            if (!n || i + n > window.size()) break;
            const int bitrate = h[2] >> 4;
            if (first < 0) first = bitrate;
            w.varies = w.varies || bitrate != first;
            const unsigned version = (h[1] >> 3) & 3, layer = 4 - ((h[1] >> 1) & 3);
            w.samples = layer == 1 ? 384 : layer == 3 && version != 3 ? 576 : 1152;
            w.frames++;
            w.bytes += n;
            i += n;
        }
        return w;
    };
    if (const auto head = walk(start, size_t(32) * 1024); !head.varies)
        return head.frames ? uint64_t(double(end - start) * double(head.frames) / double(head.bytes) * head.samples) : 0;
    constexpr int kWindows = 8;
    constexpr size_t kWindow = size_t(16) * 1024;
    Walk all;
    for (int k = 0; k < kWindows; k++) {
        const auto w = walk(start + (end - start) * uint64_t(k) / kWindows, kWindow);
        all.frames += w.frames;
        all.bytes += w.bytes;
        if (w.samples) all.samples = w.samples;
    }
    if (!all.frames || !all.bytes) return 0;
    return uint64_t(double(end - start) * double(all.frames) / double(all.bytes) * all.samples);
}

uint64_t mpegSoundStart(const std::filesystem::path& path) {
    const File f(path);
    return soundStartAt(f, mpegStart(f));
}

MpegLayout mpegLayout(const std::filesystem::path& path) {
    const File f(path);
    const uint64_t start = mpegStart(f);
    return {soundStartAt(f, start), soundEnd(f), vbriSamplesAt(f, start), lengthDeclaredAt(f, start)};
}

std::optional<EncoderTrim> mp4EncoderTrim(const std::filesystem::path& path, uint32_t sampleRate) {
    const File f(path);
    uint8_t h[8];
    if (!sampleRate || !f.readAt(0, h, sizeof h) || !tagIs(h + 4, "ftyp")) return std::nullopt;
    const auto moov = findBox(f, 0, f.size(), "moov");
    if (!moov) return std::nullopt;
    for (uint64_t pos = moov->start;;) {
        const auto trak = findBox(f, pos, moov->end, "trak");
        if (!trak) break;
        pos = trak->end;
        const auto mdia = findBox(f, trak->start, trak->end, "mdia");
        const auto hdlr = mdia ? findBox(f, mdia->start, mdia->end, "hdlr") : std::nullopt;
        uint8_t handler[12];
        if (!hdlr || !f.readAt(hdlr->start, handler, sizeof handler) || !tagIs(handler + 8, "soun")) continue;
        if (const auto trim = editTrim(f, *moov, *trak, *mdia, sampleRate)) return trim;
        break;
    }
    return itunesTrim(f, *moov);
}

std::optional<uint64_t> aiffSampleFrames(const std::filesystem::path& path) {
    const File f(path);
    uint8_t h[12];
    if (!f.readAt(0, h, sizeof h) || !tagIs(h, "FORM") || !(tagIs(h + 8, "AIFF") || tagIs(h + 8, "AIFC"))) return std::nullopt;
    for (uint64_t pos = 12; f.size() - pos >= 8;) {
        uint8_t chunk[14];
        if (!f.readAt(pos, chunk, 8)) return std::nullopt;
        const uint64_t size = be32(chunk + 4);
        if (tagIs(chunk, "COMM")) {
            if (size < 6 || !f.readAt(pos + 8, chunk + 8, 6)) return std::nullopt;
            return be32(chunk + 10);
        }
        pos += 8 + size + (size & 1); // chunks are padded to even sizes
    }
    return std::nullopt;
}

} // namespace camel::audio
