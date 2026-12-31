// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <chrono>
#include <cstdint>

namespace camel::platform {

uint32_t threadId();
double threadCpuMilliseconds();

enum class RaisedPriority : uint8_t { AboveNormal, Highest };
void raiseThreadPriority(RaisedPriority priority);

struct ThreadPriority {
    bool known = false;
    int now = 0, base = 0, relative = 0;
};
ThreadPriority threadPriority();

class BackgroundMode {
public:
    enum class Ends : uint8_t { IfItBegan, Always };
    explicit BackgroundMode(Ends ends);
    ~BackgroundMode();
    BackgroundMode(const BackgroundMode&) = delete;
    BackgroundMode& operator=(const BackgroundMode&) = delete;

private:
    bool ends_;
};

class SystemComponents {
public:
    SystemComponents();
    ~SystemComponents();
    SystemComponents(const SystemComponents&) = delete;
    SystemComponents& operator=(const SystemComponents&) = delete;

private:
    bool ready_ = false;
};

void sleepForOneTimerWait(std::chrono::milliseconds time);

void keepSystemAwakeFromThisThread(bool awake);

} // namespace camel::platform
