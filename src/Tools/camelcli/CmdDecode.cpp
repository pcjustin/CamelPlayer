// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <chrono>
#include <cstdio>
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

} // namespace camelcli
