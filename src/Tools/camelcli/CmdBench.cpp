// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// bench-decoders / bench-one: measurements for docs/Decoder-comparison.md (docs/Plan.md §16.5).
// Every decoder x file pair runs in its own child process so peak memory is not shared.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
#include <utility>

#include "Commands.h"
#include "Engine/decode/FormatProbe.h"
#include "Engine/decode/IDecoder.h"
#include "Tools/testaudio/TestAudio.h"
#include "Engine/verify/FlacMd5.h"
#include "Common/platform/ChildProcess.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Process.h"
#include "Common/platform/Storage.h"
#include "Common/platform/Threads.h"

using namespace camel;
using namespace camel::audio;
using nlohmann::json;

namespace camelcli {

namespace {

double nowMs() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

double peakMB() {
    return double(platform::processMemory().peakWorkingSet) / 1048576.0;
}

double workingMB() {
    return double(platform::processMemory().workingSet) / 1048576.0;
}

// Every format the probe recognizes is benchmarked; other files are skipped.
bool recognized(const std::filesystem::path& path) {
    try {
        probeFormat(path);
        return true;
    } catch (const Error&) {
        return false;
    }
}

} // namespace

// How long a file outside the file cache, as one on a NAS, takes to give its first quarter second, and then the one at its
// middle.
json coldTimes(DecoderKind kind, const std::filesystem::path& file) {
    json r{{"decoder", decoderName(kind)}, {"file", utf8Of(file.filename())}, {"format", formatName(probeFormat(file))}};
    platform::dropFromCache(file);
    try {
        double t0 = nowMs();
        const auto dec = openDecoder(kind, file);
        const SourceInfo in = dec->info();
        const size_t quarter = in.sampleRate / 4;
        std::vector<int32_t> buf(quarter * in.channels);
        const auto play = [&] {
            for (size_t got = 0, n = 1; got < quarter && n; got += n) n = dec->read(buf.data(), quarter - got);
        };
        play();
        r["startMs"] = nowMs() - t0;
        const uint64_t frames = in.totalFrames ? in.totalFrames : dec->estimatedFrames();
        t0 = nowMs();
        dec->seek(frames / 2);
        play();
        r["middleMs"] = nowMs() - t0;
    } catch (const Error& e) {
        r["openError"] = std::string(errorCodeName(e.code())) + ": " + e.what();
    }
    return r;
}

// bench-one <decoder> <file> [--cold]: prints one JSON object.
int cmdBenchOne(const Args& args) {
    auto pos = positional(args);
    if (pos.size() < 2) return 2;
    DecoderKind kind;
    if (!decoderFromId(pos[0], kind)) return 2;
    const std::filesystem::path file = pathFromUtf8(pos[1]);
    if (flag(args, "--cold")) {
        std::printf("%s\n", coldTimes(kind, file).dump().c_str());
        return 0;
    }
    json r;
    r["decoder"] = decoderName(kind);
    r["file"] = utf8Of(file.filename());
    const double baseMB = workingMB();
    std::unique_ptr<IDecoder> dec;
    double t0 = nowMs();
    try {
        dec = openDecoder(kind, file);
    } catch (const Error& e) {
        r["openError"] = std::string(errorCodeName(e.code())) + ": " + e.what();
        std::printf("%s\n", r.dump().c_str());
        return 0;
    }
    r["openMs"] = nowMs() - t0;
    const SourceInfo in = dec->info();
    r["rate"] = in.sampleRate;
    r["bits"] = in.bitsPerSample;
    r["channels"] = in.channels;
    r["totalFrames"] = in.totalFrames;

    // 1. Pure sequential decode: speed, CPU, memory, for every format alike.
    constexpr size_t kMaxReferenceSamples = size_t(64) << 20;
    const AudioFormat format = probeFormat(file);
    std::vector<int32_t> buf(4096 * size_t(in.channels));
    uint64_t frames = 0;
    std::vector<double> readMs; // each read's CPU time, for how even the load is
    double c0 = platform::threadCpuMilliseconds();
    t0 = nowMs();
    try {
        for (double before = c0;;) {
            const size_t n = dec->read(buf.data(), 4096);
            if (!n) break;
            frames += n;
            const double now = platform::threadCpuMilliseconds();
            readMs.push_back(now - std::exchange(before, now));
        }
    } catch (const Error& e) {
        r["decodeError"] = std::string(errorCodeName(e.code())) + ": " + e.what();
    }
    r["format"] = formatName(format);
    r["decodeMs"] = nowMs() - t0;
    r["cpuMs"] = platform::threadCpuMilliseconds() - c0;
    r["framesDecoded"] = frames;
    if (!readMs.empty()) {
        const auto p99 = readMs.begin() + ptrdiff_t(readMs.size() * 99 / 100);
        std::ranges::nth_element(readMs, p99);
        r["readP99Ms"] = *p99;
    }
    r["peakMB"] = peakMB() - baseMB;

    // The seek reference for formats without a libFLAC one: a second, untimed decode of what the first decoded, when
    // it fits.
    const bool keep = format != AudioFormat::Flac && !r.contains("decodeError") && frames * in.channels <= kMaxReferenceSamples;
    std::vector<int32_t> linear;
    if (keep) {
        auto again = openDecoder(kind, file);
        linear.reserve(size_t(frames * in.channels));
        while (size_t n = again->read(buf.data(), 4096))
            linear.insert(linear.end(), buf.begin(), buf.begin() + ptrdiff_t(n * in.channels));
    }

    // 2. A separate decode with STREAMINFO MD5 for FLAC, so the pure decode time above excludes hashing.
    r["md5Status"] = "n/a";
    if (format == AudioFormat::Flac && !r.contains("decodeError")) {
        r["md5Status"] = "none";
        if (in.md5) {
            auto again = openDecoder(kind, file);
            FlacMd5 md5(in.bitsPerSample);
            t0 = nowMs();
            while (size_t n = again->read(buf.data(), 4096)) md5.update(buf.data(), n * in.channels);
            r["md5Ms"] = nowMs() - t0;
            const auto digest = md5.finish();
            r["md5"] = toHex(digest);
            r["md5Status"] = *in.md5 == digest ? "ok" : "mismatch";
        }
    }

    // 3. Seek accuracy against the libFLAC reference, or against this decoder's own linear decode.
    if (!r.contains("decodeError") && frames > 8192 && (format == AudioFormat::Flac || keep)) {
        testaudio::ReferenceDecode ref;
        if (format == AudioFormat::Flac)
            ref = testaudio::referenceDecode(file);
        else
            ref.samples = std::move(linear);
        if (ref.error.empty()) {
            const size_t ch = in.channels;
            uint64_t lcg = 12345;
            int exact = 0, total = 0, failed = 0;
            json misses = json::array();
            double sumMs = 0, maxMs = 0;
            for (int i = 0; i < 20; i++) {
                lcg = lcg * 6364136223846793005ull + 1442695040888963407ull;
                uint64_t target = (lcg >> 20) % (frames - 4096);
                if (i == 0) target = 0;
                if (i == 1) target = frames - 4096;
                double s0 = nowMs();
                try {
                    dec->seek(target);
                    size_t got = 0;
                    while (got < 4096) {
                        size_t n = dec->read(buf.data() + got * ch, 4096 - got);
                        if (!n) break;
                        got += n;
                    }
                    double ms = nowMs() - s0;
                    sumMs += ms;
                    maxMs = std::max(maxMs, ms);
                    total++;
                    if (got == 4096 &&
                        std::equal(buf.begin(), buf.begin() + ptrdiff_t(4096 * ch), ref.samples.begin() + ptrdiff_t(target * ch)))
                        exact++;
                    else {
                        // find how far off the decoder landed: compare against the reference around the target
                        long long offset = 0;
                        for (long long d = -8192; d <= 8192 && got >= 16; d++) {
                            long long at = (long long)target + d;
                            if (at < 0 || uint64_t(at) + 16 > ref.samples.size() / ch) continue;
                            if (std::equal(buf.begin(), buf.begin() + ptrdiff_t(16 * ch),
                                           ref.samples.begin() + ptrdiff_t(at * ch))) {
                                offset = d;
                                break;
                            }
                        }
                        misses.push_back({{"target", target}, {"got", got}, {"offsetFrames", offset}});
                    }
                } catch (const Error& e) {
                    failed++;
                    misses.push_back({{"target", target}, {"error", e.what()}});
                }
            }
            r["seek"] = {
                {"tried", 20}, {"exact", exact}, {"failed", failed}, {"avgMs", total ? sumMs / total : 0.0}, {"maxMs", maxMs}};
            if (!misses.empty()) r["seek"]["misses"] = misses;
        }
    }
    std::printf("%s\n", r.dump().c_str());
    return 0;
}

// bench-decoders <dir|files...> [--runs N] [--out results.json] [--cold]
int cmdBenchDecoders(const Args& args) {
    std::vector<std::filesystem::path> files;
    for (const auto& name : positional(args)) {
        const auto p = pathFromUtf8(name);
        if (std::filesystem::is_directory(p)) {
            for (auto& e : std::filesystem::directory_iterator(p))
                if (recognized(e.path())) files.push_back(e.path());
        } else {
            files.emplace_back(p);
        }
    }
    std::sort(files.begin(), files.end());
    if (files.empty()) {
        std::puts("usage: bench-decoders <dir|files...> [--runs N] [--out results.json] [--cold]");
        return 2;
    }
    const int runs = option(args, "--runs") ? std::stoi(*option(args, "--runs")) : 3;
    if (runs < 1) {
        std::puts("bench-decoders: --runs must be 1 or more");
        return 2;
    }
    const bool cold = flag(args, "--cold");
    const char* const measure = cold ? "startMs" : "decodeMs";
    const auto self = platform::programPath();
    json all = json::array();
    for (auto& f : files) {
        for (DecoderKind k : decodersFor(probeFormat(f))) {
            std::vector<json> results;
            for (int run = 0; run < runs; run++) {
                const auto finished =
                    platform::runForItsOutput("\"" + utf8Of(self) + "\" bench-one " + std::string(decoderId(k)) + " \"" +
                                              utf8Of(std::filesystem::absolute(f)) + (cold ? "\" --cold" : "\""));
                if (!finished) throw std::runtime_error("cannot run bench-one");
                json j;
                try {
                    j = json::parse(finished->output);
                } catch (...) {
                    j = {{"decoder", decoderName(k)},
                         {"file", utf8Of(f.filename())},
                         {"crash", true},
                         {"exitCode", finished->exitCode}};
                }
                results.push_back(j);
            }
            // Keep the run with the median decode or start time, or the first crash: a crash sorts first, with no decode time,
            // and the median would hide it.
            const auto crashes = std::ranges::count_if(results, [](const json& j) { return j.contains("crash"); });
            std::sort(results.begin(), results.end(),
                      [&](const json& a, const json& b) { return a.value(measure, 0.0) < b.value(measure, 0.0); });
            const auto crashed = std::ranges::find_if(results, [](const json& j) { return j.contains("crash"); });
            json best = crashed != results.end() ? *crashed : results[results.size() / 2];
            best["runs"] = runs;
            best["crashes"] = crashes;
            std::printf("%-26s %-10s ", utf8Of(f.filename()).c_str(), decoderName(k));
            if (best.contains("crash"))
                std::printf("CRASH (exit 0x%08lX) in %lld of %d runs\n", (unsigned long)best.value("exitCode", 0u),
                            static_cast<long long>(crashes), runs);
            else if (best.contains("openError"))
                std::printf("open: %s\n", best["openError"].get<std::string>().c_str());
            else if (cold)
                std::printf("start %8.1f ms  middle %8.1f ms\n", best.value("startMs", 0.0), best.value("middleMs", 0.0));
            else {
                double secs = framesToSeconds(best.value("framesDecoded", 0ull), best.value("rate", 1u));
                std::printf("%8.1f ms (%5.0fx) cpu %8.1f ms  mem %6.1f MB  md5 %-8s", best.value("decodeMs", 0.0),
                            secs / (best.value("decodeMs", 1.0) / 1000), best.value("cpuMs", 0.0), best.value("peakMB", 0.0),
                            best.value("md5Status", "").c_str());
                if (best.contains("md5Ms")) std::printf(" (decode+md5 %.1f ms)", best.value("md5Ms", 0.0));
                if (best.contains("decodeError"))
                    std::printf(" error after %llu frames: %s", best.value("framesDecoded", 0ull),
                                best["decodeError"].get<std::string>().c_str());
                if (best.contains("seek"))
                    std::printf(" seek %d/%d exact, avg %.2f ms", best["seek"].value("exact", 0), best["seek"].value("tried", 0),
                                best["seek"].value("avgMs", 0.0));
                std::puts("");
            }
            all.push_back(best);
        }
    }
    if (auto out = option(args, "--out")) {
        std::ofstream o(pathFromUtf8(*out), std::ios::binary);
        o << all.dump(2);
    }
    return 0;
}

} // namespace camelcli
