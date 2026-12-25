// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>

namespace camel {

class ReasonedError : public std::runtime_error {
public:
    ReasonedError(std::string reason, const std::string& detail) : std::runtime_error(detail), reason(std::move(reason)) {}
    std::string reason;
};

inline constexpr const char* kFailureReasons[] = {"network", "answer",  "download", "write",  "read",
                                                  "copy",    "differs", "notEmpty", "choice", "lost"};

inline std::string failureKey(const std::string& reason) {
    return "Reason_" + (std::ranges::find(kFailureReasons, reason) == std::end(kFailureReasons) ? "other" : reason);
}

} // namespace camel
