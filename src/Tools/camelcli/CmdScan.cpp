// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// scan-bench: times building a library from one folder, such as a NAS folder, as the player builds it, without touching
// the player's own library.
#include <windows.h>
// windows.h comes first
#include <shlobj.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>

#include "Commands.h"
#include "ScanBenchData.h"
#include "Common/util/ChosenDataFolder.h"
#include "Common/platform/Paths.h"
#include "Server/Artwork/ArtworkCache.h"
#include "Server/Library/LibraryScanner.h"
#include "Server/Library/LibraryStore.h"
#include "Server/Library/LibraryText.h"

namespace camelcli {

namespace {

// %LOCALAPPDATA%\CamelPlayer, the folder the data was moved to and the folder CAMELPLAYER_DATA names, without making
// any.
std::vector<std::filesystem::path> playerData() {
    std::vector<std::filesystem::path> folders;
    if (auto own = camel::defaultDataFolder(); !own.empty()) folders.push_back(std::move(own));
    if (auto chosen = camel::chosenDataFolder(); !chosen.empty()) folders.push_back(std::move(chosen));
    std::wstring measured(32768, L'\0');
    measured.resize(GetEnvironmentVariableW(L"CAMELPLAYER_DATA", measured.data(), DWORD(measured.size())));
    if (!measured.empty() && measured.size() < 32768) folders.emplace_back(measured);
    return folders;
}

} // namespace

// scan-bench <folder> [--data <dir>] [--speed low|medium|high]: builds a fresh library of <folder> in <dir> (default
// %TEMP%\camelcli-scan-bench) at that scan speed (default low, the player's),
// the way the player does: scan, fingerprints, cover thumbnails and search text; then scans it again unchanged, as
// every start of the player does. <dir> must be missing, empty or one scan-bench made; the player's own data is never
// used.
int cmdScanBench(const Args& args) {
    const auto rest = positional(args);
    if (rest.empty()) {
        std::puts("usage: scan-bench <folder> [--data <dir>] [--speed low|medium|high]");
        return 2;
    }
    namespace fs = std::filesystem;
    const fs::path folder = camel::pathFromUtf8(rest[0]);
    const auto dataOption = option(args, "--data");
    const fs::path data = dataOption ? camel::pathFromUtf8(*dataOption) : fs::temp_directory_path() / L"camelcli-scan-bench";
    if (const auto refused = clearBenchData(data, playerData())) {
        std::fprintf(stderr, "scan-bench: %s is left as it is: %s\n", camel::utf8Of(data).c_str(), refused->c_str());
        return 2;
    }
    const auto started = std::chrono::steady_clock::now();
    camel::server::LibraryStore store(data);
    camel::server::LibraryTextIndex text(store);
    camel::server::LibraryScanner scanner(store);
    camel::server::ArtworkCache artwork(data / L"thumbs");
    const auto root = scanner.addRoot(folder);
    const auto seconds = [](auto since) {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
    };
    const auto step = [&](const char* what, auto&& work) {
        const auto at = std::chrono::steady_clock::now();
        const std::string result = work();
        std::printf("%-12s %7.2f s  %s\n", what, seconds(at), result.c_str());
        std::fflush(stdout);
    };
    // A folder just added is scanned at the scan speed, as is the work following it.
    const auto speed = option(args, "--speed").value_or("low");
    store.setScanSpeed(speed == "high"     ? camel::ScanSpeed::High
                       : speed == "medium" ? camel::ScanSpeed::Medium
                                           : camel::ScanSpeed::Low);
    step("scan", [&] {
        const auto report = scanner.scan(root);
        auto db = store.openReader();
        return "complete=" + std::to_string(report.complete) + ", " +
               std::to_string(db.scalar("SELECT COUNT(*) FROM files WHERE available=1").value_or(0)) + " files, " +
               std::to_string(db.scalar("SELECT COUNT(*) FROM tracks").value_or(0)) + " tracks, " +
               std::to_string(db.scalar("SELECT COUNT(*) FROM albums").value_or(0)) + " albums, " +
               std::to_string(db.scalar("SELECT COUNT(*) FROM albums WHERE cover_id IS NOT NULL").value_or(0)) + " with covers";
    });
    step("fingerprint", [&] {
        const auto report = scanner.fingerprint(root);
        return "complete=" + std::to_string(report.complete) + ", " + std::to_string(report.hashed) + " files";
    });
    step("thumbnails", [&] { return std::to_string(artwork.prepare(store, {})) + " album covers"; });
    step("search text", [&] {
        text.waitIdle();
        return std::string("ready");
    });
    std::printf("%-12s %7.2f s\n", "total", seconds(started));
    step("rescan", [&] { return "complete=" + std::to_string(scanner.scan(root).complete); });
    return 0;
}

} // namespace camelcli
