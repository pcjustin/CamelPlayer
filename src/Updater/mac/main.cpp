// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// CamelUpdater on the Mac (docs/Plan.md §8.6), run from the temp folder with the player's process and the folders.

#include <libproc.h>
#include <signal.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "Common/platform/ChildProcess.h"
#include "Updater/Install.h"
#include "Updater/UpdateFiles.h"

namespace {

namespace fs = std::filesystem;
namespace files = camel::updatefiles;

std::string quoted(const std::string& text) {
    return "\"" + text + "\"";
}

std::vector<pid_t> players(const fs::path& program) {
    std::vector<pid_t> pids(size_t(proc_listallpids(nullptr, 0)) + 64);
    pids.resize(size_t(std::max(0, proc_listallpids(pids.data(), int(pids.size() * sizeof(pid_t))))));
    std::erase_if(pids, [&](pid_t pid) {
        char path[PROC_PIDPATHINFO_MAXSIZE];
        std::error_code error;
        return proc_pidpath(pid, path, sizeof path) <= 0 || !fs::equivalent(path, program, error);
    });
    return pids;
}

void waitFor(pid_t pid) {
    while (kill(pid, 0) == 0 || errno == EPERM) usleep(100000);
}

} // namespace

int main(int argc, char** argv) {
    std::map<std::string, std::string> args;
    for (int i = 1; i + 1 < argc; i += 2) args[argv[i]] = argv[i + 1];
    for (const char* needed : {"--pid", "--app", "--files", "--data", "--version"})
        if (args[needed].empty()) return 2;
    const auto wide = [](const std::string& text) { return std::wstring(text.begin(), text.end()); };
    const fs::path files = args["--files"], data = args["--data"];
    const camel::updater::Options options{
        args["--app"], files, data, files.parent_path() / files::kDataBackup, wide(args["--version"]), wide(args["--from"]), {}};

    const auto stamp = [](const char* format) {
        char text[64];
        const time_t now = time(nullptr);
        strftime(text, sizeof text, format, localtime(&now));
        return std::string(text);
    };
    const auto logFile = data / "logs" / stamp("updater-%Y%m%d.log");
    camel::updater::Host host;
    host.log = [&](const std::wstring& text) {
        std::ofstream(logFile, std::ios::app) << stamp("%H:%M:%S ") << std::string(text.begin(), text.end()) << '\n';
    };
    host.startPlayer = [&](const fs::path&) {
        std::string command = "/usr/bin/open ";
        for (const char* name : {"CAMELPLAYER_DATA", "CAMELPLAYER_UPDATE_URL"})
            if (const char* value = getenv(name)) command += "--env " + quoted(std::string(name) + "=" + value) + " ";
        command += quoted(options.app.string());
        // The Mac may still be noting that the old app has quit.
        for (int attempt = 0; attempt < 5; ++attempt) {
            const auto opened = camel::platform::runForItsOutput(command);
            if (opened && opened->exitCode == 0) return;
            sleep(1);
        }
        host.log(L"CamelPlayer could not be opened");
    };
    host.playerRunning = [&] { return !players(options.app / files::kPlayer).empty(); };
    host.endPlayer = [&] {
        for (const pid_t pid : players(options.app / files::kPlayer)) {
            kill(pid, SIGKILL);
            waitFor(pid);
        }
    };

    host.log(L"updating to " + options.version);
    waitFor(pid_t(std::stoi(args["--pid"]))); // however long the player takes to end
    return camel::updater::install(options, host) == camel::updater::Outcome::Installed ? 0 : 1;
}
