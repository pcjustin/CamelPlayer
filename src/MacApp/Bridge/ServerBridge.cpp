// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "MacApp/Bridge/ServerBridge.h"

#include <exception>
#include <mutex>

#include "Common/platform/Paths.h"
#include "Common/util/CrashDump.h"
#include "Common/util/Log.h"
#include "ControlPoint/SnapshotForward.h"
#include "Server/Library/LibraryStore.h"
#include "Server/Playback/Outputs.h"

namespace camel::mac {

namespace {

Fault faultOf(const server::CancellationToken& token) {
    const auto fault = [&token](FaultKind kind, const char* detail) {
        return Fault{token.cancelled() ? FaultKind::Cancelled : kind, detail};
    };
    try {
        throw;
    } catch (const server::LibraryRevisionChanged& e) {
        return fault(FaultKind::Changed, e.what());
    } catch (const server::NewerLibraryError& e) {
        return fault(FaultKind::Newer, e.what());
    } catch (const NewerSettingsError& e) {
        return fault(FaultKind::Newer, e.what());
    } catch (const server::LibraryUnavailableError& e) {
        return fault(FaultKind::LibraryBusy, e.what());
    } catch (const SettingsUnavailableError& e) {
        return fault(FaultKind::SettingsBusy, e.what());
    } catch (const std::exception& e) {
        return fault(FaultKind::Other, e.what());
    } catch (...) {
        return fault(FaultKind::Other, "unknown error");
    }
}

template <class Call>
auto guarded(const server::CancellationToken& token, const Call& call) noexcept -> Outcome<decltype(call())> {
    try {
        return {call(), {}};
    } catch (...) {
        return {std::nullopt, faultOf(token)};
    }
}

} // namespace

// The Server may still be telling a listener it was asked to drop, so the mutex is what makes listen() wait for it.
struct ServerBridge::Listener {
    std::mutex mutex;
    void* context = nullptr;
    void (*event)(void*, const server::Snapshot*) = nullptr;
};

ServerBridge::ServerBridge(std::shared_ptr<server::IServer> server)
    : server_(std::move(server)), listener_(std::make_shared<Listener>()) {}

StampOutcome ServerBridge::submit(const server::Command& command) const noexcept {
    return guarded({}, [&] { return server_->submit(command); });
}

void ServerBridge::listen(void* context, void (*event)(void*, const server::Snapshot*)) const {
    {
        std::scoped_lock lock(listener_->mutex);
        listener_->context = context;
        listener_->event = event;
    }
    if (!event) return server_->setListener({});
    server_->setListener([listener = listener_, forward = std::make_shared<ui::SnapshotForward>()](const server::Event& e) {
        if (!forward->forward(e)) return;
        std::scoped_lock lock(listener->mutex);
        if (listener->event) listener->event(listener->context, &e.snapshot);
    });
}

TrackRowsOutcome ServerBridge::trackRows(server::TrackSort sort, bool descending, const GroupFilter& filter, int64_t offset,
                                         int64_t limit, Revision revision,
                                         const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->browseTrackRows(sort, descending, filter, offset, limit, revision, token); });
}

TrackRowsOutcome ServerBridge::smartTracks(server::SmartList list, int64_t offset, int64_t limit, Revision revision,
                                           const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->smartTracks(list, offset, limit, revision, token); });
}

TracksOutcome ServerBridge::searchTracks(const std::string& query, int64_t offset, int64_t limit, Revision revision,
                                         const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->searchTracks(query, offset, limit, revision, token); });
}

SearchOutcome ServerBridge::searchLibrary(const std::string& query, int64_t offset, int64_t limit, Revision revision, bool totals,
                                          const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->searchLibrary(query, offset, limit, revision, token, totals); });
}

AlbumsOutcome ServerBridge::albums(server::AlbumSort sort, bool descending, const GroupFilter& filter, int64_t offset,
                                   int64_t limit, Revision revision, const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->browseAlbums(sort, filter, offset, limit, revision, token, descending); });
}

AlbumsOutcome ServerBridge::recentAlbums(int64_t offset, int64_t limit, const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->recentlyPlayedAlbums(offset, limit, token); });
}

AlbumsOutcome ServerBridge::favoriteAlbums(int64_t offset, int64_t limit, Revision revision,
                                           const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->favoriteAlbums(offset, limit, revision, token); });
}

GroupsOutcome ServerBridge::groups(server::LibraryGroupField field, bool favoritesOnly, int64_t offset, int64_t limit,
                                   Revision revision, const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->browseGroups(field, favoritesOnly, offset, limit, revision, token); });
}

GroupsOutcome ServerBridge::favoriteArtists(int64_t offset, int64_t limit, Revision revision,
                                            const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->favoriteArtists(offset, limit, revision, token); });
}

PlaylistOutcome ServerBridge::playlistItems(int64_t playlist, int64_t offset, int64_t limit) const noexcept {
    return guarded({}, [&] { return server_->playlistItems(playlist, offset, limit); });
}

ArtworkOutcome ServerBridge::artwork(const server::ArtworkRequest& request,
                                     const server::CancellationToken& token) const noexcept {
    auto found = guarded(token, [&] { return server_->artwork(request, token); });
    if (!found.value || !*found.value) return {std::nullopt, std::move(found.fault)};
    return {utf8Of((*found.value)->path), {}};
}

RootsOutcome ServerBridge::libraryRoots() const noexcept {
    return guarded({}, [&] { return server_->libraryRoots(); });
}

BridgeOutcome openServer() noexcept {
    return guarded({}, [] { return ServerBridge(server::createLocalServer()); });
}

server::SettingsDto withOutput(const server::SettingsDto& settings, Backend backend, const std::string& id,
                               const server::DeviceCatalog& devices) {
    Settings changed = server::nativeSettings(settings);
    server::selectOutput(changed, backend, id, devices);
    return server::settingsDto(changed);
}

std::string dataFolder() {
    return utf8Of(dataDirectory());
}

void startLogs() noexcept {
    try {
        installCrashDumps(dataDirectory() / "crashdumps");
        log::init(dataDirectory() / "logs", "CamelPlayer");
        log::info("CamelPlayer starting");
    } catch (...) { // it plays without them
    }
}

void logStopped() noexcept {
    log::info("CamelPlayer stopped");
}

} // namespace camel::mac
