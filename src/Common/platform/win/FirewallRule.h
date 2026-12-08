// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace camel::platform {

struct FirewallRuleState {
    long profiles = 0;
    std::string remoteAddresses;
};

std::optional<FirewallRuleState> firewallRuleFor(const std::filesystem::path& program);
std::string firewallRuleArguments(const std::filesystem::path& program);
std::filesystem::path firewallTool();

} // namespace camel::platform
