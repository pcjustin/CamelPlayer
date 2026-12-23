// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The Mac's program folder is CamelPlayer.app, which nothing but the package is in, so the new one takes its place whole,
// in one exchange of names: an update ended at any moment leaves the old app or the new one, never a mixture.

#include "Updater/Install.h"

#include <copyfile.h>
#include <sys/stdio.h>

#include <cerrno>
#include <fstream>
#include <stdexcept>
#include <system_error>
#include <thread>

#include "Updater/UpdateFiles.h"

namespace camel::updater {

namespace {

namespace fs = std::filesystem;
namespace files = camel::updatefiles;

[[noreturn]] void fail(const std::string& what) {
    throw std::runtime_error(what + ": " + std::generic_category().message(errno));
}

void snapshotData(const Options& o) {
    fs::remove_all(o.dataBackup);
    fs::create_directories(o.dataBackup);
    for (const auto* name : files::kDataFiles)
        if (fs::exists(o.data / name)) fs::copy_file(o.data / name, o.dataBackup / name);
}

// A file without a copy was made by the new version and goes; without the folder of copies nothing is known, and the
// data stays as it is.
// False when a file could not be put back; it is then as the new version left it, and its copy is kept.
bool restoreData(const Options& o, const Host& host) {
    std::error_code error;
    if (!fs::is_directory(o.dataBackup, error)) {
        if (host.log) host.log(L"the data's copy is gone; the data is left as it is");
        return true;
    }
    bool restored = true;
    for (const auto* name : files::kDataFiles) {
        const auto copy = o.dataBackup / name, file = o.data / name;
        if (!fs::exists(copy, error)) {
            fs::remove(file, error);
            continue;
        }
        // Moved, which needs no room on a full disk; from another volume, copied whole before it takes the file's place.
        fs::rename(copy, file, error);
        if (!error) continue;
        auto beside = file;
        beside += ".restored";
        error.clear();
        fs::copy_file(copy, beside, fs::copy_options::overwrite_existing, error);
        if (!error) fs::rename(beside, file, error);
        if (!error) continue;
        restored = false;
        if (host.log) host.log(L"a file of the data could not be put back; its copy is kept in " + o.dataBackup.wstring());
        fs::remove(beside, error);
    }
    return restored;
}

// The player opened again meanwhile keeps the data open: it ends first, however long that takes.
void waitForPlayer(const Host& host) {
    while (host.playerRunning()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

void removeSignals(const Options& o) {
    std::error_code error;
    fs::remove(o.data / files::kStarted, error);
    fs::remove(o.data / files::kStarting, error);
}

// A player that said it is starting may open and migrate the data for as long as it needs, while it runs.
bool started(const Options& o, const Host& host) {
    using namespace std::chrono;
    const auto start = steady_clock::now();
    bool starting = false;
    for (;;) {
        if (fs::exists(o.data / files::kStarted)) return true;
        starting = starting || fs::exists(o.data / files::kStarting);
        const auto elapsed = steady_clock::now() - start;
        if (elapsed >= host.startTimeout && !starting) return false;
        if (elapsed >= host.launchGrace && !host.playerRunning()) return false;
        std::this_thread::sleep_for(milliseconds(100));
    }
}

} // namespace

Outcome install(const Options& o, const Host& host) {
    // Beside the app, as names are exchanged only within a volume.
    const auto other = o.app.parent_path() / ".CamelPlayer-update.app";
    const auto exchange = [&] { return renamex_np(other.c_str(), o.app.c_str(), RENAME_SWAP) == 0; };
    const auto log = [&](const std::string& text) {
        if (host.log) host.log(std::wstring(text.begin(), text.end()));
    };
    const auto keepOld = [&](const wchar_t* kind, bool restored = true) {
        std::error_code error;
        fs::remove_all(other, error);
        if (restored) fs::remove_all(o.dataBackup, error);
        removeSignals(o);
        writeResult(o.data, kind, o.version);
        host.startPlayer(o.app / files::kPlayer);
        return Outcome::RolledBack;
    };
    std::error_code error;
    try {
        fs::remove_all(other); // left by an update that was ended midway
        if (copyfile(o.files.c_str(), other.c_str(), nullptr, COPYFILE_ALL | COPYFILE_RECURSIVE) != 0)
            fail("the new app cannot be copied");
        removeSignals(o);
        do {
            waitForPlayer(host);
            snapshotData(o);
        } while (host.playerRunning());
        if (!exchange()) fail("the new app cannot take the old one's place");
    } catch (const std::exception& e) {
        log(std::string("installing failed: ") + e.what());
        return keepOld(L"undone");
    }
    writeResult(o.data, L"installed", o.version, o.previous);
    host.startPlayer(o.app / files::kPlayer);
    if (!started(o, host)) {
        log("the new version did not start");
        if (host.playerRunning()) host.endPlayer();
        if (!exchange()) {
            log("the old app cannot be put back; it is left beside the new one");
            return Outcome::RolledBack;
        }
        return keepOld(L"failed", restoreData(o, host));
    }
    fs::remove_all(other, error);
    fs::remove_all(o.dataBackup, error);
    removeSignals(o);
    fs::remove(o.data / files::kResult, error);
    log("installed");
    return Outcome::Installed;
}

void writeResult(const fs::path& data, const wchar_t* kind, const std::wstring& version, const std::wstring& previous) {
    const auto narrow = [](const std::wstring& text) { return std::string(text.begin(), text.end()); }; // words and digits
    std::ofstream(data / files::kResult, std::ios::binary | std::ios::trunc)
        << narrow(kind) << ' ' << narrow(version) << (previous.empty() ? "" : " ") << narrow(previous) << '\n';
}

} // namespace camel::updater
