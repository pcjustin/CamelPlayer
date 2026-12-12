// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/SystemInfo.h"

#include <SystemConfiguration/SystemConfiguration.h>
#include <sys/sysctl.h>

namespace camel::platform {

namespace {

std::string sysctlText(const char* name) {
    char value[256] = {};
    size_t size = sizeof value;
    if (sysctlbyname(name, value, &size, nullptr, 0) != 0) return {};
    return value;
}

} // namespace

std::string systemDescription() {
    return "macOS " + sysctlText("kern.osproductversion") + ", build " + sysctlText("kern.osversion");
}

std::string computerName() {
    CFStringRef name = SCDynamicStoreCopyComputerName(nullptr, nullptr);
    if (!name) return {};
    char text[256] = {};
    const bool copied = CFStringGetCString(name, text, sizeof text, kCFStringEncodingUTF8);
    CFRelease(name);
    return copied ? text : std::string();
}

} // namespace camel::platform
