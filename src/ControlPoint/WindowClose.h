// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <optional>

#include "Server/Api/ServerApi.h"

namespace ui {

// What the window sends its Server as it closes for good: on the Server's own computer a pause, which silences the
// devices first, as a stop would also forget the positions the next start restores; nothing from a Control point, which
// leaves the Server's zones as they are.
inline std::optional<camel::server::Command> commandOnClose(bool filesHere) {
    if (!filesHere) return std::nullopt;
    camel::server::Command pause;
    pause.kind = camel::server::CommandKind::PauseAll;
    return pause;
}

} // namespace ui
