// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <map>
#include <optional>
#include <set>
#include <string>

#include "Server/Api/ServerApi.h"

namespace ui {

struct FailedWork {
    std::string folder;
    camel::server::Failure failure;
};

class OwnWork {
public:
    void submitted(uint64_t command, camel::server::CommandKind kind, const std::string& folder) {
        using enum camel::server::CommandKind;
        commands_.insert(command);
        switch (kind) {
        case AddLibraryRoot:
        case RemoveLibraryRoot:
        case ResetPlayStatistics:
        case SetFavorite:
        case SetAlbumFavorite:
        case SetArtistFavorite:
        case ShowAirPlayCode:
            folders_[command] = folder;
            break;
        default:
            break;
        }
    }

    bool asked(uint64_t command) {
        const bool own = commands_.contains(command);
        commands_.erase(commands_.begin(), commands_.upper_bound(command));
        return own;
    }

    std::optional<FailedWork> failed(const camel::server::FinishedWork& finished) {
        std::optional<FailedWork> out;
        if (const auto own = folders_.find(finished.command); own != folders_.end() && finished.failure)
            out = FailedWork{own->second, *finished.failure};
        folders_.erase(folders_.begin(), folders_.upper_bound(finished.command));
        return out;
    }

private:
    std::set<uint64_t> commands_;
    std::map<uint64_t, std::string> folders_;
};

} // namespace ui
