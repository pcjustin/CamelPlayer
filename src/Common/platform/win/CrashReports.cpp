// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/CrashReports.h"

#include <windows.h>
#include <dbghelp.h>
#include <processsnapshot.h>

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <cwchar>
#include <iterator>

#include "Common/platform/win/WideText.h"

#pragma comment(lib, "dbghelp.lib")

namespace camel::platform {

namespace {

constexpr UINT kAbortExitCode = 3;

wchar_t g_longPathOfFolder[32768];
DWORD g_fatalReportLimitMs = 20000;
std::atomic_flag g_fatalReportWritten;

struct DumpRequest {
    const char* suffix;
    DWORD threadId;
    EXCEPTION_POINTERS* exception;
    std::atomic<HANDLE> copy{nullptr};
};

BOOL CALLBACK dumpFromSnapshot(void*, const PMINIDUMP_CALLBACK_INPUT input, PMINIDUMP_CALLBACK_OUTPUT output) {
    if (input->CallbackType == IsProcessSnapshotCallback) output->Status = S_FALSE;
    return TRUE;
}

HANDLE copyOfProcessIn(HPSS snapshot) {
    PSS_VA_CLONE_INFORMATION clone{};
    return PssQuerySnapshot(snapshot, PSS_QUERY_VA_CLONE_INFORMATION, &clone, sizeof clone) == ERROR_SUCCESS ? clone.VaCloneHandle
                                                                                                             : nullptr;
}

void endSnapshot(HPSS snapshot) {
    if (HANDLE copy = copyOfProcessIn(snapshot)) TerminateProcess(copy, 0);
    PssFreeSnapshot(GetCurrentProcess(), snapshot);
}

DWORD WINAPI writeDump(void* parameter) {
    auto& request = *static_cast<DumpRequest*>(parameter);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t path[std::size(g_longPathOfFolder) + 64];
    const int pathLength = swprintf(path, std::size(path), L"%s\\crash-%04u%02u%02u-%02u%02u%02u%hs.dmp", g_longPathOfFolder,
                                    t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, request.suffix);
    if (pathLength < 0 || size_t(pathLength) >= std::size(path)) return 1;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return 1;
    MINIDUMP_EXCEPTION_INFORMATION info{request.threadId, request.exception, FALSE};
    const auto type =
        MINIDUMP_TYPE(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithUnloadedModules);
    constexpr auto kCapture = PSS_CAPTURE_VA_CLONE | PSS_CAPTURE_THREADS | PSS_CAPTURE_THREAD_CONTEXT | PSS_CREATE_BREAKAWAY |
                              PSS_CREATE_BREAKAWAY_OPTIONAL | PSS_CREATE_USE_VM_ALLOCATIONS;
    HPSS snapshot = nullptr;
    const bool snapped = PssCaptureSnapshot(GetCurrentProcess(), kCapture, CONTEXT_ALL, &snapshot) == ERROR_SUCCESS;
    if (snapped) request.copy.store(copyOfProcessIn(snapshot));
    MINIDUMP_CALLBACK_INFORMATION fromSnapshot{dumpFromSnapshot, nullptr};
    MiniDumpWriteDump(snapped ? HANDLE(snapshot) : GetCurrentProcess(), GetCurrentProcessId(), f, type,
                      request.exception ? &info : nullptr, nullptr, snapped ? &fromSnapshot : nullptr);
    if (snapped) endSnapshot(snapshot);
    CloseHandle(f);
    return 0;
}

HANDLE startWriterWithAStackOfItsOwn(DumpRequest& request) {
    return CreateThread(nullptr, 0, writeDump, &request, 0, nullptr);
}

void writeFatalReport(const char* suffix, EXCEPTION_POINTERS* exception, UINT exitCode) {
    if (g_fatalReportWritten.test_and_set()) return;
    DumpRequest request{suffix, GetCurrentThreadId(), exception};
    if (HANDLE writer = startWriterWithAStackOfItsOwn(request)) {
        const bool writerIsHeld = WaitForSingleObject(writer, g_fatalReportLimitMs) != WAIT_OBJECT_0;
        if (writerIsHeld) {
            if (HANDLE copy = request.copy.load()) TerminateProcess(copy, 0);
            TerminateProcess(GetCurrentProcess(), exitCode);
        }
        CloseHandle(writer);
    }
}

LONG WINAPI onCrash(EXCEPTION_POINTERS* exception) {
    writeFatalReport("", exception, exception->ExceptionRecord->ExceptionCode);
    return EXCEPTION_CONTINUE_SEARCH;
}

void onAbort(int) {
    writeFatalReport("-abort", nullptr, kAbortExitCode);
}

void onPureCall() {
    writeFatalReport("-purecall", nullptr, kAbortExitCode);
    std::abort();
}

void onInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) {
    writeFatalReport("-invalid-parameter", nullptr, kAbortExitCode);
    std::abort();
}

} // namespace

void writeCrashReportsTo(const std::filesystem::path& folder, std::chrono::milliseconds fatalReportLimit) {
    g_fatalReportLimitMs = DWORD(fatalReportLimit.count());
    wcsncpy_s(g_longPathOfFolder, longPath(folder).c_str(), _TRUNCATE);
    SetUnhandledExceptionFilter(onCrash);
    signal(SIGABRT, onAbort);
    _set_purecall_handler(onPureCall);
    _set_invalid_parameter_handler(onInvalidParameter);
}

std::filesystem::path crashReportFolder() {
    return g_longPathOfFolder;
}

void writeFatalReportOnce(const char* suffix) {
    writeFatalReport(suffix, nullptr, kAbortExitCode);
}

void writeReportOfRunningProcess(const char* suffix) {
    DumpRequest request{suffix, GetCurrentThreadId(), nullptr};
    if (HANDLE writer = startWriterWithAStackOfItsOwn(request)) {
        WaitForSingleObject(writer, INFINITE);
        CloseHandle(writer);
    }
}

} // namespace camel::platform
