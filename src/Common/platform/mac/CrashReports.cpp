// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/CrashReports.h"

#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iterator>

namespace camel::platform {

// No minidumps on the Mac: a report is text, the stack of every thread with each address as module + offset,
// written under the name Windows gives its dump so the shared pruning keeps finding it.

namespace {

constexpr int kFatalSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGSYS, SIGABRT};
constexpr size_t kDeepestStack = 128;
constexpr uintptr_t kAddressBits = (uintptr_t(1) << 47) - 1; // strips pointer authentication from return addresses

char g_folder[PATH_MAX];
unsigned g_fatalReportLimitSeconds = 20;
std::atomic_flag g_fatalReportWritten;

void writeLine(int file, const char* format, auto... values) {
    char line[1024];
    const int length = std::snprintf(line, sizeof line, format, values...);
    if (length > 0) write(file, line, std::min(size_t(length), sizeof line - 1));
}

void writeFrame(int file, size_t index, uintptr_t address) {
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(address), &info) && info.dli_fname) {
        const char* module = std::strrchr(info.dli_fname, '/');
        writeLine(file, "  #%zu 0x%016lx %s+0x%lx %s\n", index, address, module ? module + 1 : info.dli_fname,
                  address - uintptr_t(info.dli_fbase), info.dli_sname ? info.dli_sname : "");
    } else {
        writeLine(file, "  #%zu 0x%016lx\n", index, address);
    }
}

bool readAddress(uintptr_t at, uintptr_t& value) {
    vm_size_t copied = 0;
    return vm_read_overwrite(mach_task_self(), at, sizeof value, reinterpret_cast<vm_address_t>(&value), &copied) ==
               KERN_SUCCESS &&
           copied == sizeof value;
}

// Only Mach calls while the thread is held: a lock it holds (malloc's, dyld's) would otherwise stop the report.
size_t heldStackOf(thread_act_t thread, uintptr_t (&frames)[kDeepestStack]) {
    if (thread_suspend(thread) != KERN_SUCCESS) return 0;
    size_t depth = 0;
    arm_thread_state64_t state{};
    mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
    if (thread_get_state(thread, ARM_THREAD_STATE64, reinterpret_cast<thread_state_t>(&state), &count) == KERN_SUCCESS) {
        frames[depth++] = uintptr_t(arm_thread_state64_get_pc(state));
        frames[depth++] = uintptr_t(arm_thread_state64_get_lr(state));
        uintptr_t frame = uintptr_t(arm_thread_state64_get_fp(state));
        while (frame && frame % 16 == 0 && depth < kDeepestStack) {
            uintptr_t next = 0, returnAddress = 0;
            if (!readAddress(frame, next) || !readAddress(frame + sizeof frame, returnAddress) || !returnAddress) break;
            frames[depth++] = returnAddress;
            if (next <= frame) break;
            frame = next;
        }
    }
    thread_resume(thread);
    return depth;
}

void writeThreadName(int file, thread_act_t thread, const char* note) {
    char name[64] = {};
    if (pthread_t handle = pthread_from_mach_thread_np(thread)) pthread_getname_np(handle, name, sizeof name);
    writeLine(file, "\nthread %u %s%s\n", thread, name, note);
}

void writeReport(const char* suffix, int signal) {
    const time_t now = time(nullptr);
    tm t{};
    localtime_r(&now, &t);
    char path[PATH_MAX + 64];
    const int pathLength = std::snprintf(path, sizeof path, "%s/crash-%04d%02d%02d-%02d%02d%02d%s.dmp", g_folder,
                                         t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, suffix);
    if (pathLength < 0 || size_t(pathLength) >= sizeof path) return;
    const int file = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (file < 0) return;
    writeLine(file, "CamelPlayer report%s, process %d, signal %d\n", suffix, getpid(), signal);
    const thread_act_t self = mach_thread_self();
    writeThreadName(file, self, " (reporting)");
    void* frames[kDeepestStack];
    const int depth = backtrace(frames, int(std::size(frames)));
    for (int i = 0; i < depth; ++i) writeFrame(file, size_t(i), uintptr_t(frames[i]));
    thread_act_array_t threads = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &threads, &count) == KERN_SUCCESS) {
        for (mach_msg_type_number_t i = 0; i < count; ++i) {
            uintptr_t stack[kDeepestStack];
            if (const size_t stackDepth = threads[i] == self ? 0 : heldStackOf(threads[i], stack)) {
                writeThreadName(file, threads[i], "");
                for (size_t frame = 0; frame < stackDepth; ++frame) writeFrame(file, frame, stack[frame] & kAddressBits);
            }
            mach_port_deallocate(mach_task_self(), threads[i]);
        }
        vm_deallocate(mach_task_self(), vm_address_t(threads), count * sizeof(thread_act_t));
    }
    mach_port_deallocate(mach_task_self(), self);
    close(file);
}

void writeFatalReport(const char* suffix, int signal) {
    if (g_fatalReportWritten.test_and_set()) return;
    alarm(g_fatalReportLimitSeconds);
    writeReport(suffix, signal);
    alarm(0);
}

void onFatalSignal(int signal) {
    writeFatalReport(signal == SIGABRT ? "-abort" : "", signal);
}

} // namespace

void writeCrashReportsTo(const std::filesystem::path& folder, std::chrono::milliseconds fatalReportLimit) {
    g_fatalReportLimitSeconds = unsigned(std::max<int64_t>(1, std::chrono::ceil<std::chrono::seconds>(fatalReportLimit).count()));
    std::error_code error;
    const auto absolute = std::filesystem::absolute(folder, error).lexically_normal();
    std::snprintf(g_folder, sizeof g_folder, "%s", absolute.c_str());
    struct sigaction action{};
    action.sa_handler = onFatalSignal;
    action.sa_flags = SA_RESETHAND;
    sigemptyset(&action.sa_mask);
    for (const int signal : kFatalSignals) sigaction(signal, &action, nullptr);
}

std::filesystem::path crashReportFolder() {
    return g_folder;
}

void writeFatalReportOnce(const char* suffix) {
    writeFatalReport(suffix, 0);
}

void writeReportOfRunningProcess(const char* suffix) {
    writeReport(suffix, 0);
}

} // namespace camel::platform
