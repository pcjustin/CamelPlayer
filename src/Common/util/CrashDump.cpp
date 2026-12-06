// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/util/CrashDump.h"

#include <windows.h>
#include <dbghelp.h>
#include <processsnapshot.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <vector>

#include "Common/platform/win/WideText.h"
#include "Common/util/Log.h"

#pragma comment(lib, "dbghelp.lib")

namespace camel {
namespace {

wchar_t g_dir[32768]; // as a \\?\ path, so a data folder past MAX_PATH is written to whole
DWORD g_fatalDumpLimitMs = 20000;
std::atomic_flag g_fatalDumped;

struct DumpRequest {
    const wchar_t* suffix;
    DWORD threadId;
    EXCEPTION_POINTERS* exception;
};

DWORD WINAPI writeDump(void* parameter) {
    const auto& request = *static_cast<const DumpRequest*>(parameter);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t path[std::size(g_dir) + 64];
    const int pathLength = swprintf(path, std::size(path), L"%s\\crash-%04u%02u%02u-%02u%02u%02u%s.dmp", g_dir, t.wYear, t.wMonth,
                                    t.wDay, t.wHour, t.wMinute, t.wSecond, request.suffix);
    if (pathLength < 0 || size_t(pathLength) >= std::size(path)) return 1;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return 1;
    MINIDUMP_EXCEPTION_INFORMATION info{request.threadId, request.exception, FALSE};
    // The memory the stacks point at holds the paths and names being worked on, small enough to send.
    const auto type =
        MINIDUMP_TYPE(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithUnloadedModules);
    // Written from a snapshot, the process's threads are stopped only while it is taken: written from the process itself,
    // they stay stopped until the dump is done, and a crashed thread waiting for it could not end the process when the
    // writer waits for a lock that thread holds.
    constexpr auto kCapture = PSS_CAPTURE_VA_CLONE | PSS_CAPTURE_THREADS | PSS_CAPTURE_THREAD_CONTEXT | PSS_CREATE_BREAKAWAY |
                              PSS_CREATE_BREAKAWAY_OPTIONAL | PSS_CREATE_USE_VM_ALLOCATIONS;
    HPSS snapshot = nullptr;
    const bool snapped = PssCaptureSnapshot(GetCurrentProcess(), kCapture, CONTEXT_ALL, &snapshot) == ERROR_SUCCESS;
    MINIDUMP_CALLBACK_INFORMATION fromSnapshot{[](void*, const PMINIDUMP_CALLBACK_INPUT input, PMINIDUMP_CALLBACK_OUTPUT output) {
                                                   if (input->CallbackType == IsProcessSnapshotCallback) output->Status = S_FALSE;
                                                   return TRUE;
                                               },
                                               nullptr};
    MiniDumpWriteDump(snapped ? HANDLE(snapshot) : GetCurrentProcess(), GetCurrentProcessId(), f, type,
                      request.exception ? &info : nullptr, nullptr, snapped ? &fromSnapshot : nullptr);
    if (snapped) {
        // Freeing the snapshot left its copy of the process, a whole copy of its memory, running until Windows restarted.
        PSS_VA_CLONE_INFORMATION clone{};
        if (PssQuerySnapshot(snapshot, PSS_QUERY_VA_CLONE_INFORMATION, &clone, sizeof clone) == ERROR_SUCCESS &&
            clone.VaCloneHandle)
            TerminateProcess(clone.VaCloneHandle, 0);
        PssFreeSnapshot(GetCurrentProcess(), snapshot);
    }
    CloseHandle(f);
    return 0;
}

// A thread of its own writes the dump: a thread that overflowed its stack has none left to write it with.
void dumpFrom(const wchar_t* suffix, EXCEPTION_POINTERS* exception) {
    DumpRequest request{suffix, GetCurrentThreadId(), exception};
    if (HANDLE writer = CreateThread(nullptr, 0, writeDump, &request, 0, nullptr)) {
        WaitForSingleObject(writer, INFINITE);
        CloseHandle(writer);
    }
}

constexpr UINT kAbortCode = 3; // what abort() ends the process with

// The writer may need a lock the crashed thread holds, the heap's or the loader's: then the process ends without its
// dump, with the crash's own code, rather than staying, and holding the single instance, for ever.
void dumpFatal(const wchar_t* suffix, EXCEPTION_POINTERS* exception, UINT exitCode) {
    if (g_fatalDumped.test_and_set()) return;
    DumpRequest request{suffix, GetCurrentThreadId(), exception};
    if (HANDLE writer = CreateThread(nullptr, 0, writeDump, &request, 0, nullptr)) {
        // `request` is on this stack: a writer still running must not outlive it, so the process ends here.
        if (WaitForSingleObject(writer, g_fatalDumpLimitMs) != WAIT_OBJECT_0) TerminateProcess(GetCurrentProcess(), exitCode);
        CloseHandle(writer);
    }
}

LONG WINAPI onCrash(EXCEPTION_POINTERS* ep) {
    dumpFatal(L"", ep, ep->ExceptionRecord->ExceptionCode);
    return EXCEPTION_CONTINUE_SEARCH;
}

// abort(), std::terminate and CRT checks end the process without an unhandled exception reaching onCrash.
void onAbort(int) {
    dumpFatal(L"-abort", nullptr, kAbortCode);
}

void onPureCall() {
    dumpFatal(L"-purecall", nullptr, kAbortCode);
    std::abort();
}

void onInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) {
    dumpFatal(L"-invalid-parameter", nullptr, kAbortCode);
    std::abort();
}

double privateMegabytes() {
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof counters;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof counters))
        return 0;
    return double(counters.PrivateUsage) / (1024 * 1024);
}

} // namespace

void writeCrashDump(const wchar_t* suffix) {
    dumpFatal(suffix, nullptr, kAbortCode);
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
    g_fatalDumpLimitMs = DWORD(fatalDumpLimit.count());
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    pruneCrashDumps(dir, kKeptCrashDumps);
    wcsncpy_s(g_dir, longPath(dir).c_str(), _TRUNCATE);
    SetUnhandledExceptionFilter(onCrash);
    signal(SIGABRT, onAbort);
    _set_purecall_handler(onPureCall);
    _set_invalid_parameter_handler(onInvalidParameter);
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
                  dumpFrom(L"-hang", nullptr);
                  // A session whose UI stalls again and again keeps the limit a start keeps.
                  pruneCrashDumps(g_dir, kKeptCrashDumps);
              }
              if (const double megabytes = privateMegabytes(); megabytes >= nextMemoryReport) {
                  log::warn("memory: %.0f MB private memory", megabytes);
                  while (nextMemoryReport <= megabytes) nextMemoryReport += kMemoryStepMegabytes;
              }
              std::this_thread::sleep_for(kTick);
          }
      }) {}

} // namespace camel
