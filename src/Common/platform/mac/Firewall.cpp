// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Firewall.h"

namespace camel::platform {

// macOS asks the user for local network access itself; there is no rule to add, so none is ever missing.
bool firewallRuleExists() {
    return true;
}

bool addFirewallRule() {
    return true;
}

bool publicNetworkConnected() {
    return false;
}

} // namespace camel::platform
