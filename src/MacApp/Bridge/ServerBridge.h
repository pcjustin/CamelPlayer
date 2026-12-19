// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// IServer for the Mac app (docs/Plan.md §17.7), which Swift imports through its C++ interoperability. The API's own types
// are Swift's values; what would throw gives an Outcome, as a C++ exception that reaches Swift ends the process.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "ControlPoint/AccentShades.h"
#include "Server/Api/ServerApi.h"

namespace camel::mac {

// Changed: the library changed since the listing's revision. Newer: a newer CamelPlayer wrote the data. LibraryBusy and
// SettingsBusy: the file cannot be opened right now, and trying again may do.
enum class FaultKind : uint8_t { None, Cancelled, Changed, Newer, LibraryBusy, SettingsBusy, Other };

struct Fault {
    FaultKind kind = FaultKind::None;
    std::string detail;
};

template <class T> struct Outcome {
    std::optional<T> value;
    Fault fault;
};

using StampOutcome = Outcome<server::CommandStamp>;
using TrackRowsOutcome = Outcome<server::LibraryTrackRowPage>;
using TracksOutcome = Outcome<server::LibraryTrackPage>;
using AlbumsOutcome = Outcome<server::LibraryAlbumPage>;
using GroupsOutcome = Outcome<server::LibraryGroupPage>;
using SearchOutcome = Outcome<server::LibrarySearchResults>;
using PlaylistOutcome = Outcome<server::PlaylistPage>;
using ArtworkOutcome = Outcome<std::string>;
using RootsOutcome = Outcome<std::vector<server::LibraryRootInfo>>;

using Revision = std::optional<uint64_t>;
using GroupFilter = std::optional<server::LibraryGroupFilter>;

// Copies share one Server. Every call may come from any thread; the library's wait on the disk.
class ServerBridge {
public:
    explicit ServerBridge(std::shared_ptr<server::IServer> server);

    StampOutcome submit(const server::Command& command) const noexcept;
    server::Snapshot snapshot() const { return server_->snapshot(); }
    // `event` runs on the Server's worker with `context`, and not for one that moves only the position. A null `event`
    // ends it; none runs once this returns.
    void listen(void* context, void (*event)(void* context, const server::Snapshot* snapshot)) const;
    void shutdown() const { server_->shutdown(); }

    TrackRowsOutcome trackRows(server::TrackSort sort, bool descending, const GroupFilter& filter, int64_t offset, int64_t limit,
                               Revision revision, const server::CancellationToken& token) const noexcept;
    TrackRowsOutcome smartTracks(server::SmartList list, int64_t offset, int64_t limit, Revision revision,
                                 const server::CancellationToken& token) const noexcept;
    TracksOutcome searchTracks(const std::string& query, int64_t offset, int64_t limit, Revision revision,
                               const server::CancellationToken& token) const noexcept;
    SearchOutcome searchLibrary(const std::string& query, int64_t offset, int64_t limit, Revision revision, bool totals,
                                const server::CancellationToken& token) const noexcept;
    AlbumsOutcome albums(server::AlbumSort sort, bool descending, const GroupFilter& filter, int64_t offset, int64_t limit,
                         Revision revision, const server::CancellationToken& token) const noexcept;
    AlbumsOutcome recentAlbums(int64_t offset, int64_t limit, const server::CancellationToken& token) const noexcept;
    AlbumsOutcome favoriteAlbums(int64_t offset, int64_t limit, Revision revision,
                                 const server::CancellationToken& token) const noexcept;
    GroupsOutcome groups(server::LibraryGroupField field, bool favoritesOnly, int64_t offset, int64_t limit, Revision revision,
                         const server::CancellationToken& token) const noexcept;
    GroupsOutcome favoriteArtists(int64_t offset, int64_t limit, Revision revision,
                                  const server::CancellationToken& token) const noexcept;
    PlaylistOutcome playlistItems(int64_t playlist, int64_t offset, int64_t limit) const noexcept;
    // The thumbnail's file; no value and no fault when there is no picture.
    ArtworkOutcome artwork(const server::ArtworkRequest& request, const server::CancellationToken& token) const noexcept;
    RootsOutcome libraryRoots() const noexcept;
    server::DataRecovery dataRecovery() const { return server_->dataRecovery(); }

private:
    std::shared_ptr<server::IServer> server_;
    struct Listener;
    std::shared_ptr<Listener> listener_;
};

using BridgeOutcome = Outcome<ServerBridge>;
BridgeOutcome openServer() noexcept;

// `settings` with that output in use.
server::SettingsDto withOutput(const server::SettingsDto& settings, Backend backend, const std::string& id,
                               const server::DeviceCatalog& devices);
// The accent color chosen in the settings; none follows the Mac's.
inline std::optional<ui::Rgb> chosenAccent(const server::SettingsDto& settings) {
    return ui::parseAccent(settings.accentColor);
}
std::string dataFolder();
// The program's log and crash reports, kept in the data folder's logs and crashdumps; once, before openServer().
void startLogs() noexcept;
void logStopped() noexcept;

} // namespace camel::mac
