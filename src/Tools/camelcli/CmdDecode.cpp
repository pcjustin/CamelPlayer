// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <vector>

#include "Commands.h"
#include "Common/platform/Paths.h"
#include "Engine/decode/FormatProbe.h"
#include "Engine/decode/IDecoder.h"
#include "Engine/verify/FlacMd5.h"

using namespace camel;
using namespace camel::audio;

namespace camelcli {

std::optional<std::string> option(const Args& args, const char* name) {
    for (size_t i = 0; i + 1 < args.size(); i++)
        if (args[i] == name) return args[i + 1];
    return std::nullopt;
}

bool flag(const Args& args, const char* name) {
    for (auto& a : args)
        if (a == name) return true;
    return false;
}

std::vector<std::string> positional(const Args& args) {
    std::vector<std::string> out;
    for (size_t i = 0; i < args.size(); i++) {
        if (args[i].starts_with("--")) {
            if (i + 1 < args.size() && !args[i + 1].starts_with("--")) i++;
            continue;
        }
        out.push_back(args[i]);
    }
    return out;
}

int cmdDecode(const Args& args) {
    auto files = positional(args);
    if (files.empty()) {
        std::puts("usage: decode <file> [--decoder id|all]");
        return 2;
    }
    std::string which = option(args, "--decoder").value_or("all");
    std::vector<DecoderKind> kinds; // empty: every decoder registered for the file's format
    if (which != "all") {
        DecoderKind k;
        if (!decoderFromId(which, k)) throw std::runtime_error("unknown decoder " + which);
        kinds.push_back(k);
    }
    int failures = 0;
    for (const auto& name : files) {
        const auto file = pathFromUtf8(name);
        std::printf("%s\n", name.c_str());
        std::vector<DecoderKind> fileKinds = kinds;
        if (fileKinds.empty()) {
            const auto registered = decodersFor(probeFormat(file));
            fileKinds.assign(registered.begin(), registered.end());
        }
        for (DecoderKind k : fileKinds) {
            auto t0 = std::chrono::steady_clock::now();
            try {
                auto dec = openDecoder(k, file);
                const auto& in = dec->info();
                FlacMd5 md5(in.bitsPerSample);
                std::vector<int32_t> buf(size_t{4096} * in.channels);
                uint64_t frames = 0;
                while (size_t n = dec->read(buf.data(), 4096)) {
                    md5.update(buf.data(), n * in.channels);
                    frames += n;
                }
                auto digest = md5.finish();
                double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                const char* verdict = !in.md5 ? "no MD5" : (*in.md5 == digest ? "MD5 OK" : "MD5 MISMATCH");
                if (in.md5 && *in.md5 != digest) failures++;
                std::printf("  %-10s %u Hz %u ch %u bit, %llu frames, %.3f s (%.0fx) %s %s\n", decoderName(k), in.sampleRate,
                            in.channels, in.bitsPerSample, (unsigned long long)frames, s,
                            s > 0 ? framesToSeconds(frames, in.sampleRate) / s : 0.0, toHex(digest).c_str(), verdict);
            } catch (const Error& e) {
                failures++;
                std::printf("  %-10s ERROR %s: %s\n", decoderName(k), errorCodeName(e.code()), e.what());
            }
        }
    }
    return failures ? 1 : 0;
}

namespace {

// A decoder's whole output, read in step with another's; an error ends it.
struct Side {
    std::unique_ptr<IDecoder> decoder;
    std::string error;
    std::vector<int32_t> ints;
    std::vector<float> floats;

    Side(DecoderKind kind, const std::filesystem::path& file) {
        attempt([&] { decoder = openDecoder(kind, file); });
    }
    size_t read(size_t frames, bool lossy) {
        const size_t channels = decoder->info().channels;
        size_t got = 0;
        attempt([&] {
            if (lossy) {
                floats.resize(frames * channels);
                for (size_t n = 1; n && got < frames; got += n)
                    n = decoder->readFloat(floats.data() + got * channels, frames - got);
            } else {
                ints.resize(frames * channels);
                for (size_t n = 1; n && got < frames; got += n) n = decoder->read(ints.data() + got * channels, frames - got);
            }
        });
        return got;
    }

private:
    void attempt(const auto& work) {
        try {
            work();
        } catch (const Error& e) {
            error = std::string(errorCodeName(e.code())) + ": " + e.what();
        }
    }
};

// What tells the two apart, or nothing; `note` is what a lossy pair differs by.
std::string difference(Side& a, Side& b, std::string& note) {
    if (!a.decoder || !b.decoder) return a.error.empty() == b.error.empty() ? "" : "opens in one only";
    const SourceInfo x = a.decoder->info(), y = b.decoder->info();
    if (x.sampleRate != y.sampleRate || x.channels != y.channels || x.bitsPerSample != y.bitsPerSample)
        return "another sample rate, channel count or depth";
    if (x.totalFrames != y.totalFrames)
        note = "lengths told: " + std::to_string(x.totalFrames) + " and " + std::to_string(y.totalFrames);
    const bool lossy = a.decoder->readsFloat() && b.decoder->readsFloat();
    constexpr size_t kFrames = 4096;
    uint64_t frames = 0;
    double sum = 0, peak = 0;
    for (bool more = true; more;) {
        const size_t got = a.read(kFrames, lossy), other = b.read(kFrames, lossy), samples = std::min(got, other) * x.channels;
        if (lossy) {
            for (size_t i = 0; i < samples; i++) {
                const double d = double(a.floats[i]) - b.floats[i];
                sum += d * d;
                peak = std::max(peak, std::abs(d));
            }
        } else if (const auto at = std::mismatch(a.ints.begin(), a.ints.begin() + ptrdiff_t(samples), b.ints.begin()).first;
                   at != a.ints.begin() + ptrdiff_t(samples)) {
            return "samples from frame " + std::to_string(frames + uint64_t(at - a.ints.begin()) / x.channels);
        }
        frames += std::min(got, other);
        if (got != other) return "one ends at frame " + std::to_string(frames) + " " + (a.error.empty() ? b.error : a.error);
        more = got == kFrames && a.error.empty() && b.error.empty();
    }
    if (a.error.empty() != b.error.empty()) return "one fails at frame " + std::to_string(frames) + " " + a.error + b.error;
    if (lossy && frames) {
        char text[96];
        std::snprintf(text, sizeof text, "%speak %.1f dB, RMS %.1f dB", note.empty() ? "" : ", ", 20 * std::log10(peak),
                      10 * std::log10(sum / double(frames * x.channels)));
        note += text;
    }
    return "";
}

} // namespace

int cmdCompareDecoders(const Args& args) {
    DecoderKind kind = DecoderKind::Camel;
    const auto named = option(args, "--decoder");
    if (positional(args).empty() || !named) {
        std::puts("usage: compare-decoders <dir|files...> --decoder id [--against id]");
        return 2;
    }
    if (!decoderFromId(*named, kind)) throw std::runtime_error("unknown decoder " + *named);
    std::optional<DecoderKind> against;
    if (const auto other = option(args, "--against"); other && !decoderFromId(*other, against.emplace()))
        throw std::runtime_error("unknown decoder " + *other);
    std::vector<std::filesystem::path> files;
    for (const auto& name : positional(args)) {
        const auto path = pathFromUtf8(name);
        if (!std::filesystem::is_directory(path)) {
            files.push_back(path);
            continue;
        }
        for (const auto& entry : std::filesystem::recursive_directory_iterator(path))
            if (entry.is_regular_file()) files.push_back(entry.path());
    }
    std::ranges::sort(files);
    int compared = 0, different = 0, refused = 0;
    for (const auto& file : files) {
        AudioFormat format{};
        try {
            format = probeFormat(file);
        } catch (const Error&) {
            continue;
        }
        const DecoderKind other = against.value_or(defaultDecoder(format));
        if (!supports(format, kind) || !supports(format, other) || kind == other) continue;
        Side a(kind, file), b(other, file);
        std::string note;
        const auto found = difference(a, b, note);
        compared++;
        if (!found.empty()) different++;
        if (!a.error.empty() && !b.error.empty()) {
            refused++;
            note = "both fail: " + a.error;
        }
        if (!found.empty() || !note.empty())
            std::printf("%s %s: %s%s%s\n", found.empty() ? "     " : "DIFF ", utf8Of(file).c_str(), found.c_str(),
                        found.empty() || note.empty() ? "" : ", ", note.c_str());
    }
    std::printf("%d files compared, %d differ, %d fail in both\n", compared, different, refused);
    return different ? 1 : 0;
}

} // namespace camelcli
