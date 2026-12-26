// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "MacApp/Bridge/ServerBridge.h"
#include "Server/Support/Updates.h"

namespace camel::mac {

using ReleaseOutcome = Outcome<server::update::Release>;
using PreparedOutcome = Outcome<server::update::Prepared>;
using CheckOutcome = Outcome<server::update::InstallCheck>;

DoneOutcome cleanDownload() noexcept;
ReleaseOutcome newerRelease() noexcept;
ReleaseOutcome sameRelease() noexcept;

class Download {
public:
    PreparedOutcome run(const server::update::Release& release) const noexcept;
    void cancel() const { state_->token.cancel(); }
    int percent() const { return state_->percent; }

private:
    struct State {
        server::CancellationToken token;
        std::atomic<int> percent = -1;
    };
    std::shared_ptr<State> state_ = std::make_shared<State>();
};

bool mayReplaceApp();
DoneOutcome startUpdater(const server::update::Release& release, const server::update::Prepared& prepared) noexcept;

CheckOutcome checkInstallation(bool full) noexcept;
std::string fileLines(const server::update::InstallCheck& check, const std::string& missing, const std::string& damaged);

std::optional<server::update::Result> updateResult(bool installedOnly);
void signalStarting();
std::string changesSince(const std::string& previous);

} // namespace camel::mac
