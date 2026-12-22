// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#if defined(_WIN32)
#include <windows.h>
#endif

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "Common/AudioFormat.h"
#include "Common/platform/Process.h"
#include "Engine/decode/IDecoder.h"
#include "Tools/testaudio/TestAudio.h"

#if !defined(_WIN32)
// wil's scope_exit, which the Windows tests take from wil itself.
namespace wil {
template <typename Exit> std::shared_ptr<void> scope_exit(Exit exit) {
    return {nullptr, [exit = std::move(exit)](void*) { exit(); }};
}
} // namespace wil
#endif

namespace testutil {

// How many times longer an AddressSanitizer or ThreadSanitizer build takes, for time limits that stand for an algorithm's cost: a
// quadratic step still misses them by far. AirPlay's pairing, whose big-number arithmetic it slows about 25 times, has its own:
// for the waits a fake receiver's pairing has to fit in.
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define CAMEL_SLOW_BUILD
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(CAMEL_SLOW_BUILD)
inline constexpr int kSlowdown = 4;
inline constexpr int kPairingSlowdown = 25;
#else
inline constexpr int kSlowdown = 1;
inline constexpr int kPairingSlowdown = 1;
#endif

// build\testtmp (next to build\<Configuration>\tests\tests.exe); avoids %TEMP%, which Storage Sense may wipe. A GoogleTest
// shard has a folder of its own in it, as many tests use fixed names.
inline std::filesystem::path tempDir() {
    static const std::string shard = [] {
#if defined(_WIN32)
        char index[16]{};
        GetEnvironmentVariableA("GTEST_SHARD_INDEX", index, DWORD(sizeof index));
#else
        const char* set = std::getenv("GTEST_SHARD_INDEX");
        const std::string_view index = set ? set : "";
#endif
        return std::string_view(index).empty() ? std::string() : "shard-" + std::string(index);
    }();
    const auto exe = camel::platform::programPath();
    auto dir = exe.parent_path().parent_path().parent_path() / L"testtmp" / shard;
    std::filesystem::create_directories(dir);
    return dir;
}

// A file committed in tests/fixtures, which tests/fixtures/README.md lists.
inline std::filesystem::path fixtureFile(const std::string& name) {
    const auto exe = camel::platform::programPath();
    return exe.parent_path().parent_path().parent_path().parent_path() / L"tests" / L"fixtures" / name;
}

inline void copyFixture(const std::string& name, const std::filesystem::path& to) {
    std::filesystem::create_directories(to.parent_path());
    std::filesystem::copy_file(fixtureFile(name), to, std::filesystem::copy_options::overwrite_existing);
}

// Short versions of the §16.6 files, generated once per test run.
inline std::filesystem::path testFile(const char* name) {
    static std::once_flag once;
    std::call_once(once, [] {
        auto dir = tempDir();
        using camel::audio::testaudio::GenSpec;
        for (GenSpec s : {GenSpec{"16-44.1k", 44100, 16, 2, 2.0}, GenSpec{"24-96k", 96000, 24, 2, 2.0},
                          GenSpec{"no-md5", 48000, 16, 2, 1.0, false}})
            camel::audio::testaudio::writeFlac(dir / (s.name + ".flac"), s);
        camel::audio::testaudio::writeCorrupted(dir / "24-96k.flac", dir / "damaged.flac");
        camel::audio::testaudio::writeTruncated(dir / "24-96k.flac", dir / "truncated.flac");
        // Random bytes after the last frame, with no tag, as some rips carry.
        std::ifstream in(dir / "24-96k.flac", std::ios::binary);
        std::vector<char> bytes((std::istreambuf_iterator<char>(in)), {});
        std::mt19937 random(5);
        for (int i = 0; i < 20152; ++i) bytes.push_back(char(random() & 0xff));
        std::ofstream(dir / "trailing.flac", std::ios::binary).write(bytes.data(), std::streamsize(bytes.size()));
    });
    return tempDir() / (std::string(name) + ".flac");
}

// A FLAC file for `spec`, generated on first use next to the testFile set.
inline std::filesystem::path generatedFile(const camel::audio::testaudio::GenSpec& spec) {
    const auto path = tempDir() / (spec.name + ".flac");
    std::error_code error;
    if (!std::filesystem::exists(path, error)) camel::audio::testaudio::writeFlac(path, spec);
    return path;
}

inline std::filesystem::path acceptanceFile(const char* name) {
    const auto exe = camel::platform::programPath();
    const auto dir = tempDir() / "acceptance" / exe.parent_path().parent_path().filename();
    static std::once_flag once;
    std::call_once(once, [&] { camel::audio::testaudio::generateAll(dir); });
    return dir / (std::string(name) + ".flac");
}

// Formats a decoder is known not to handle (findings recorded in docs/Decoder-comparison.md). Opening such a file must
// throw camel::audio::Error instead of crashing or producing wrong samples.
inline bool knownUnsupported(camel::audio::DecoderKind k, uint32_t sampleRate) {
    return k == camel::audio::DecoderKind::Symphonia && sampleRate > 655350;
}

} // namespace testutil
