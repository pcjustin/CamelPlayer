// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma clang diagnostic ignored "-Wunused-private-field"

#include "Common/platform/Threads.h"

#include <IOKit/pwr_mgt/IOPMLib.h>
#include <pthread.h>

#include <ctime>
#include <thread>

namespace camel::platform {

namespace {

thread_local qos_class_t g_classBeforeBackground = QOS_CLASS_DEFAULT;

bool beganBackground() {
    const qos_class_t current = qos_class_self();
    if (current == QOS_CLASS_BACKGROUND || pthread_set_qos_class_self_np(QOS_CLASS_BACKGROUND, 0) != 0) return false;
    g_classBeforeBackground = current == QOS_CLASS_UNSPECIFIED ? QOS_CLASS_DEFAULT : current;
    return true;
}

} // namespace

uint32_t threadId() {
    uint64_t id = 0;
    pthread_threadid_np(nullptr, &id);
    return uint32_t(id);
}

double threadCpuMilliseconds() {
    timespec t{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return double(t.tv_sec) * 1000.0 + double(t.tv_nsec) / 1'000'000.0;
}

void raiseThreadPriority(RaisedPriority priority) {
    pthread_set_qos_class_self_np(priority == RaisedPriority::Highest ? QOS_CLASS_USER_INTERACTIVE : QOS_CLASS_USER_INITIATED, 0);
}

ThreadPriority threadPriority() {
    sched_param scheduling{};
    int scheduler = 0;
    if (pthread_getschedparam(pthread_self(), &scheduler, &scheduling) != 0) return {};
    return {true, scheduling.sched_priority, scheduling.sched_priority, 0};
}

BackgroundMode::BackgroundMode(Ends ends) : ends_(beganBackground() || ends == Ends::Always) {}

BackgroundMode::~BackgroundMode() {
    if (ends_ && qos_class_self() == QOS_CLASS_BACKGROUND) pthread_set_qos_class_self_np(g_classBeforeBackground, 0);
}

SystemComponents::SystemComponents() = default;

SystemComponents::~SystemComponents() = default;

void sleepForOneTimerWait(std::chrono::milliseconds time) {
    std::this_thread::sleep_for(time);
}

void keepSystemAwakeFromThisThread(bool awake) {
    thread_local IOPMAssertionID assertion = kIOPMNullAssertionID;
    if (awake && assertion == kIOPMNullAssertionID)
        IOPMAssertionCreateWithName(kIOPMAssertionTypePreventUserIdleSystemSleep, kIOPMAssertionLevelOn,
                                    CFSTR("CamelPlayer is playing"), &assertion);
    else if (!awake && assertion != kIOPMNullAssertionID) {
        IOPMAssertionRelease(assertion);
        assertion = kIOPMNullAssertionID;
    }
}

} // namespace camel::platform
