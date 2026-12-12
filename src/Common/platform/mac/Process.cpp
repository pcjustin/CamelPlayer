// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Process.h"

#include <libproc.h>
#include <mach/mach.h>
#include <sys/time.h>
#include <unistd.h>

namespace camel::platform {

std::filesystem::path programPath() {
    char path[PROC_PIDPATHINFO_MAXSIZE] = {};
    if (proc_pidpath(getpid(), path, sizeof path) <= 0) return {};
    return path;
}

uint32_t processId() {
    return uint32_t(getpid());
}

double millisecondsSinceProcessStart() {
    proc_bsdinfo info{};
    if (proc_pidinfo(getpid(), PROC_PIDTBSDINFO, 0, &info, sizeof info) != sizeof info) return 0;
    timeval now{};
    gettimeofday(&now, nullptr);
    return double(now.tv_sec - int64_t(info.pbi_start_tvsec)) * 1000.0 +
           double(now.tv_usec - int64_t(info.pbi_start_tvusec)) / 1000.0;
}

ProcessMemory processMemory() {
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS) return {};
    return {info.phys_footprint, info.resident_size, info.resident_size_peak};
}

} // namespace camel::platform
