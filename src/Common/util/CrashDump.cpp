// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/util/CrashDump.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <vector>

#include "Common/platform/CrashReports.h"
#include "Common/platform/Process.h"
#include "Common/util/Log.h"

namespace camel {
namespace {

double privateMegabytes() {
    return double(platform::processMemory().privateBytes) / (1024 * 1024);
}

} // namespace

void writeCrashDump(const char* suffix) {
    platform::writeFatalReportOnce(suffix);
}

void pruneCrashDumps(const std::filesystem::path& dir, size_t keep) {
    std::error_code ec;
    std::vector<std::filesystem::path> dumps;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        const auto name = entry.path().filename().wstring();
        if (name.starts_with(L"crash-") && entry.path().extension() == L".dmp") dumps.push_back(entry.path());
    }
    if (dumps.size() <= keep) return;
    // crash-YYYYMMDD-hhmmss[-reason].dmp sorts by time.
    std::sort(dumps.begin(), dumps.end());
    for (size_t i = 0; i + keep < dumps.size(); ++i) std::filesystem::remove(dumps[i], ec);
}

void installCrashDumps(const std::filesystem::path& dir, std::chrono::milliseconds fatalDumpLimit) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    pruneCrashDumps(dir, kKeptCrashDumps);
    platform::writeCrashReportsTo(dir, fatalDumpLimit);
}

HangWatch::HangWatch(std::function<bool(std::function<void()>)> post, std::chrono::seconds timeout)
    : thread_([post = std::move(post), timeout](const std::stop_token& stop) {
          constexpr auto kTick = std::chrono::seconds(1);
          constexpr double kMemoryStepMegabytes = 1024;
          auto answered = std::make_shared<std::atomic<bool>>(true);
          int64_t unanswered = 0;
          bool reported = false;
          double nextMemoryReport = kMemoryStepMegabytes;
          while (!stop.stop_requested()) {
              // Ticks rather than clock time, so a sleeping PC does not count as a hang.
              if (answered->exchange(false)) {
                  if (reported) log::warn("hang: UI thread answers again after %lld s", static_cast<long long>(unanswered));
                  unanswered = 0;
                  reported = false;
                  if (!post([answered] { answered->store(true); })) return;
              } else if (++unanswered >= timeout / kTick && !reported) {
                  reported = true;
                  log::error("hang: UI thread has not answered for %lld s; %.0f MB private memory; writing a dump",
                             static_cast<long long>(unanswered), privateMegabytes());
                  platform::writeReportOfRunningProcess("-hang");
                  // A session whose UI stalls again and again keeps the limit a start keeps.
                  pruneCrashDumps(platform::crashReportFolder(), kKeptCrashDumps);
              }
              if (const double megabytes = privateMegabytes(); megabytes >= nextMemoryReport) {
                  log::warn("memory: %.0f MB private memory", megabytes);
                  while (nextMemoryReport <= megabytes) nextMemoryReport += kMemoryStepMegabytes;
              }
              std::this_thread::sleep_for(kTick);
          }
      }) {}

} // namespace camel
