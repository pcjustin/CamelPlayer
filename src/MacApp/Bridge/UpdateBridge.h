// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The updates and the installation check (docs/Plan.md §8.6) for the Mac app. What reads the network or every file waits,
// so it runs away from the main thread.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "MacApp/Bridge/ServerBridge.h"
#include "Server/Support/Updates.h"

namespace camel::mac {

// No value and no fault: there is none.
using ReleaseOutcome = Outcome<server::update::Release>;
using PreparedOutcome = Outcome<server::update::Prepared>;
using CheckOutcome = Outcome<server::update::InstallCheck>;

// The first of the three clears what an earlier update left in the temp folder.
DoneOutcome cleanDownload() noexcept;
ReleaseOutcome newerRelease() noexcept;
ReleaseOutcome sameRelease() noexcept;

// A release's package on its way. Copies share one, so that its progress is read and it is cancelled from elsewhere.
class Download {
public:
    PreparedOutcome run(const server::update::Release& release) const noexcept;
    void cancel() const { state_->token.cancel(); }
    // -1 until the size is known.
    int percent() const { return state_->percent; }

private:
    struct State {
        server::CancellationToken token;
        std::atomic<int> percent = -1;
    };
    std::shared_ptr<State> state_ = std::make_shared<State>();
};

// Whether the updater can put a new app in this one's place: not when it runs from the disk image, or where only an
// administrator may write.
bool mayReplaceApp();
// Has the updater take over once this app has quit; the fault says why it could not be started.
DoneOutcome startUpdater(const server::update::Release& release, const server::update::Prepared& prepared) noexcept;

// `full` compares the files' contents, as the first check of a version does anyway.
CheckOutcome checkInstallation(bool full) noexcept;
// "Contents/…" of each file missing or damaged, one a line.
std::string fileLines(const server::update::InstallCheck& check, const std::string& missing, const std::string& damaged);

// What the updater left to be told; signalled, as it waits for that, when it just started this version.
std::optional<server::update::Result> updateResult(bool installedOnly);
void signalStarting();
// The changes since the version replaced.
std::string changesSince(const std::string& previous);

} // namespace camel::mac
