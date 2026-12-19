// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <system_error>

#include "Common/platform/Files.h"
#include "Common/platform/Threads.h"

namespace camel {

template <class Step> bool doneOnceNotHeld(const Step& step) {
    for (int attempt = 0;; ++attempt) {
        const std::optional<platform::SystemError> error = step();
        if (!error) return true;
        if (!platform::meansHeldByAnother(*error) || attempt == 100) return false;
        platform::sleepForOneTimerWait(std::chrono::milliseconds(20));
    }
}

inline bool replacedOnceNotHeld(const std::filesystem::path& partial, const std::filesystem::path& file) {
    std::error_code ignored;
    const bool replaced = !std::filesystem::is_directory(file, ignored) &&
                          doneOnceNotHeld([&] { return platform::replaceFileOnDisk(partial, file); });
    if (!replaced) std::filesystem::remove(partial, ignored);
    return replaced;
}

} // namespace camel
