// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "MacApp/Bridge/ServerBridge.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <fstream>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "Common/platform/Paths.h"
#include "Common/Version.h"
#include "Common/util/CrashDump.h"
#include "Common/util/Log.h"
#include "Common/util/Measure.h"
#include "Common/util/ReasonedError.h"
#include "ControlPoint/FormatText.h"
#include "ControlPoint/SnapshotForward.h"
#include "Engine/ImpulseResponse.h"
#include "MacApp/Bridge/UpdateBridge.h"
#include "Server/Artwork/ArtworkProvider.h"
#include "Server/Library/LibraryStore.h"
#include "OutputBridge/PaceCheck.h"
#include "Server/Network/AirPlay.h"
#include "Server/Playback/LocalServer.h"
#include "Server/Remote/RemoteAccess.h"
#include "Server/Remote/RemoteServer.h"
#include "Server/Remote/ServerTokens.h"
#include "Server/Support/DiagnosticBundle.h"

namespace camel::mac {

namespace {

class Unreached : public std::runtime_error {
    using std::runtime_error::runtime_error;
};

Fault faultOf(const server::CancellationToken& token) {
    const auto fault = [&token](FaultKind kind, const char* detail) {
        return Fault{token.cancelled() ? FaultKind::Cancelled : kind, detail, failureKey({})};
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
    } catch (const Unreached& e) {
        return fault(FaultKind::Unreached, e.what());
    } catch (const server::NotPaired& e) {
        return fault(FaultKind::NotPaired, e.what());
    } catch (const server::VersionMismatch& e) {
        return fault(e.serverOlder ? FaultKind::ServerTooOld : FaultKind::ThisTooOld, e.serverVersion.c_str());
    } catch (const ReasonedError& e) {
        if (!token.cancelled() && e.reason != "lost") log::warn("the Server failed: %s", e.what());
        auto failed = fault(FaultKind::Other, e.what());
        failed.why = failureKey(e.reason);
        return failed;
    } catch (const std::exception& e) {
        if (!token.cancelled()) log::warn("the Server failed: %s", e.what());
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

template <class Call> DoneOutcome done(const Call& call) noexcept {
    return guarded({}, [&] {
        call();
        return true;
    });
}

} // namespace

struct ServerBridge::Listener {
    std::mutex mutex;
    void* context = nullptr;
    void (*event)(void*, const server::Snapshot*) = nullptr;
};

ServerBridge::ServerBridge(std::shared_ptr<server::IServer> server, std::shared_ptr<server::RemoteAccess> access)
    : server_(std::move(server)), access_(std::move(access)), remote_(std::dynamic_pointer_cast<server::RemoteServer>(server_)),
      listener_(std::make_shared<Listener>()) {}

void ServerBridge::shutdown() const {
    if (access_) access_->stop();
    server_->shutdown();
}

StampOutcome ServerBridge::submit(const server::Command& command) const noexcept {
    using enum server::CommandKind;
    if (command.kind == OpenAndPlay || command.kind == QueueReplace || command.kind == QueueSelect) measure::markPlayRequested();
    return guarded({}, [&] { return server_->submit(command); });
}

server::DataRecovery ServerBridge::dataRecovery() const noexcept {
    try {
        return server_->dataRecovery();
    } catch (const std::exception& e) {
        log::warn("what the Server recovered cannot be asked: %s", e.what());
        return {};
    }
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

MonthsOutcome ServerBridge::playedMonths(const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->playedMonths(token); });
}

TrackRowsOutcome ServerBridge::monthTracks(const std::string& monthStart, int64_t offset, int64_t limit, Revision revision,
                                           const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->monthTracks(monthStart, offset, limit, revision, token); });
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

InitialsOutcome ServerBridge::albumInitials(server::AlbumSort sort, bool descending,
                                            const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->albumInitials(sort, token, descending); });
}

InitialsOutcome ServerBridge::groupInitials(server::LibraryGroupField field,
                                            const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->groupInitials(field, token); });
}

NumberOutcome ServerBridge::albumPosition(server::AlbumSort sort, bool descending, const GroupFilter& filter, int64_t album,
                                          const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->albumPosition(sort, filter, false, album, token, descending).value_or(-1); });
}

NumberOutcome ServerBridge::trackPosition(server::TrackSort sort, bool descending, const GroupFilter& filter, int64_t file,
                                          const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->trackRowPosition(sort, descending, filter, file, token).value_or(-1); });
}

CreditsOutcome ServerBridge::creditParts(const Texts& credits, const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->creditParts(credits, token); });
}

AlbumOutcome ServerBridge::album(int64_t album, const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->albumDetail(album, token); });
}

ArtistOutcome ServerBridge::artist(const server::LibraryGroupFilter& artist,
                                   const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->artistPage(artist, token); });
}

DoneOutcome ServerBridge::waitIdle() const noexcept {
    return guarded({}, [&] {
        server_->waitIdle();
        return true;
    });
}

PictureOutcome ServerBridge::artistPicture(const std::string& name, bool lookUp,
                                           const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->artistPicture(name, lookUp, token); });
}

LyricsOutcome ServerBridge::lyrics(const std::string& path) const noexcept {
    return guarded({}, [&] { return server_->lyrics(path); });
}

TextsOutcome ServerBridge::albumTrackPaths(const Ids& albums, const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->albumTrackPaths(albums, token); });
}

FolderOutcome ServerBridge::browseFolder(FolderId folder, const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->browseFolder(folder, token); });
}

TrackListOutcome ServerBridge::folderTracks(int64_t folder, const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->folderTracks(folder, token); });
}

TrackListOutcome ServerBridge::folderTracksFrom(int64_t track, const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->folderTracksFrom(track, token); });
}

IdsOutcome ServerBridge::fileFolders(int64_t file) const noexcept {
    return guarded({}, [&] { return server_->fileFolders(file); });
}

HealthOutcome ServerBridge::libraryHealth(const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->libraryHealth(token); });
}

DoneOutcome ServerBridge::hideDuplicates(int64_t keep, const Ids& hide) const noexcept {
    return done([&] { server_->hideDuplicates(keep, hide); });
}

DoneOutcome ServerBridge::showDuplicates(const Ids& tracks) const noexcept {
    return done([&] { server_->showDuplicates(tracks); });
}

StatisticsOutcome ServerBridge::playStatistics(const server::PlayStatisticsQuery& query,
                                               const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->playStatistics(query, token); });
}

DetailsOutcome ServerBridge::fileDetails(const std::string& path) const noexcept {
    return guarded({}, [&] { return server_->fileDetails(path); });
}

PathOutcome ServerBridge::keepFile(const std::string& file) const noexcept {
    return guarded({}, [&] { return server_->keepFile(pathFromUtf8(file)); });
}

ImpulseOutcome ServerBridge::impulse(const std::string& file, uint32_t rate) const noexcept {
    return guarded({}, [&]() -> ImpulseAbout {
        try {
            const auto info = audio::loadImpulse(server_->readableFile(file), rate).info;
            return {{}, info.channels, info.frames, info.rates, info.converted ? info.sourceRate : 0};
        } catch (const audio::ImpulseError& e) {
            log::warn("impulse response: %s", e.what());
            return {e.problem() == audio::ImpulseProblem::Layout    ? "Convolution_Layout"
                    : e.problem() == audio::ImpulseProblem::TooLong ? "Convolution_TooLong"
                                                                    : "Convolution_Unreadable"};
        }
    });
}

PictureOutcome ServerBridge::setArtistPicture(const std::string& name, const std::string& file) const noexcept {
    return guarded({}, [&] {
        const std::filesystem::path path(file);
        if (std::filesystem::file_size(path) > server::kMaxArtworkBytes) throw std::invalid_argument("not a picture");
        std::ifstream in(path, std::ios::binary);
        return server_->setArtistPicture(name, std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {}));
    });
}

PictureOutcome ServerBridge::removeArtistPicture(const std::string& name) const noexcept {
    return guarded({}, [&] { return server_->removeArtistPicture(name); });
}

PictureOutcome ServerBridge::chooseArtist(const std::string& name, const std::string& mbid,
                                          const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->chooseArtistCandidate(name, mbid, token); });
}

FixesOutcome ServerBridge::albumFixes(int64_t album) const noexcept {
    return guarded({}, [&] { return AlbumFixes{server_->albumsMergedInto(album), server_->albumHasSplit(album)}; });
}

MergeOutcome ServerBridge::mergeCandidates(int64_t album, const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->mergeCandidates(album, token); });
}

DoneOutcome ServerBridge::mergeAlbums(int64_t main, const Ids& others) const noexcept {
    return guarded({}, [&] {
        server_->mergeAlbums(main, others);
        return true;
    });
}

DoneOutcome ServerBridge::unmergeAlbum(int64_t album) const noexcept {
    return guarded({}, [&] {
        server_->unmergeAlbum(album);
        return true;
    });
}

DoneOutcome ServerBridge::splitTracks(const Ids& tracks, const std::string& title) const noexcept {
    return guarded({}, [&] {
        server_->splitTracks(tracks, title);
        return true;
    });
}

DoneOutcome ServerBridge::undoSplit(int64_t album) const noexcept {
    return guarded({}, [&] {
        server_->undoSplit(album);
        return true;
    });
}

DoneOutcome ServerBridge::setDisc(const Ids& tracks, int64_t disc) const noexcept {
    return guarded({}, [&] {
        server_->setTrackDisc(tracks, disc ? std::optional(disc) : std::nullopt);
        return true;
    });
}

PlaylistsOutcome ServerBridge::playlists() const noexcept {
    return guarded({}, [&] { return server_->playlists(); });
}

PreviewOutcome ServerBridge::previewSelection(const Sources& sources, const server::CancellationToken& token) const noexcept {
    return guarded(token, [&] { return server_->previewSelection(sources, token); });
}

ChangeOutcome ServerBridge::createPlaylist(const std::string& name, const Sources& sources) const noexcept {
    return guarded({}, [&] { return server_->createPlaylist(name, sources); });
}

ChangeOutcome ServerBridge::addToPlaylist(int64_t playlist, const Sources& sources) const noexcept {
    return guarded({}, [&] { return server_->addToPlaylist(playlist, std::nullopt, sources); });
}

ChangeOutcome ServerBridge::editPlaylist(const server::PlaylistEdit& edit) const noexcept {
    return guarded({}, [&] { return server_->editPlaylist(edit); });
}

DoneOutcome ServerBridge::undoPlaylist(const server::PlaylistUndo& undo) const noexcept {
    return guarded({}, [&] { return server_->undoPlaylistChange(undo); });
}

ChangeOutcome ServerBridge::importPlaylist(const std::string& file) const noexcept {
    return guarded({}, [&] { return server_->importPlaylist(file); });
}

DoneOutcome ServerBridge::exportPlaylist(int64_t playlist, const std::string& file) const noexcept {
    return guarded({}, [&] {
        server_->exportPlaylist(playlist, file);
        return true;
    });
}

ChangeOutcome ServerBridge::saveQueue(const std::string& name, const std::string& zone) const noexcept {
    return guarded({}, [&] { return server_->saveQueueAsPlaylist(name, zone); });
}

PeaksOutcome ServerBridge::waveform(const std::string& file) const noexcept {
    auto found = guarded({}, [&] { return server_->waveform(file); });
    if (!found.value) return {std::nullopt, std::move(found.fault)};
    return {std::move(*found.value), {}};
}

ListenBrainzOutcome ServerBridge::listenBrainz() const noexcept {
    return guarded({}, [&] { return server_->listenBrainzStatus(); });
}

ListenBrainzOutcome ServerBridge::connectListenBrainz(const std::string& token) const noexcept {
    return guarded({}, [&] { return server_->connectListenBrainz(token); });
}

PlaylistOutcome ServerBridge::playlistItems(int64_t playlist, int64_t offset, int64_t limit) const noexcept {
    return guarded({}, [&] { return server_->playlistItems(playlist, offset, limit); });
}

PathOutcome ServerBridge::artwork(const server::ArtworkRequest& request, const server::CancellationToken& token) const noexcept {
    auto found = guarded(token, [&] { return server_->artwork(request, token); });
    if (!found.value || !*found.value) return {std::nullopt, std::move(found.fault)};
    return {utf8Of((*found.value)->path), {}};
}

RootsOutcome ServerBridge::libraryRoots() const noexcept {
    return guarded({}, [&] { return server_->libraryRoots(); });
}

ContentsOutcome ServerBridge::rootContents(int64_t root) const noexcept {
    return guarded({}, [&] { return server_->libraryRootContents(root); });
}

DoneOutcome ServerBridge::setOneAtATime(int64_t root, bool oneAtATime) const noexcept {
    return done([&] { server_->setRootOneAtATime(root, oneAtATime); });
}

ScanStartOutcome ServerBridge::scanNow(FolderId folder) const noexcept {
    return guarded({}, [&] { return server_->scanLibraryNow(folder); });
}

ScanOutcome ServerBridge::scanProgress() const noexcept {
    return guarded({}, [&] { return server_->libraryScanProgress(); });
}

LoudnessOutcome ServerBridge::loudnessProgress() const noexcept {
    return guarded({}, [&] { return server_->loudnessProgress(); });
}

DoneOutcome ServerBridge::rereadLibrary() const noexcept {
    return done([&] { server_->rereadLibrary(); });
}

DoneOutcome ServerBridge::clearCovers() const noexcept {
    return done([&] { server_->clearArtworkCache(); });
}

FileCheckOutcome ServerBridge::fileCheck() const noexcept {
    return guarded({}, [&] { return server_->fileCheckProgress(); });
}

ProblemsOutcome ServerBridge::fileProblems() const noexcept {
    return guarded({}, [&] { return server_->fileProblems(); });
}

DoneOutcome ServerBridge::checkFiles(bool start) const noexcept {
    return done([&] { server_->checkFiles(start); });
}

DoneOutcome ServerBridge::checkFilesMonthly(bool monthly) const noexcept {
    return done([&] { server_->setFileCheckMonthly(monthly); });
}

DoneOutcome ServerBridge::writeDiagnostics(const std::string& file, bool includePaths,
                                           const std::string& version) const noexcept {
    return done([&] {
        const auto zip = pathFromUtf8(file);
        server_->writeDiagnosticBundle(zip, includePaths, version);
        if (filesHere()) return;
        server::DiagnosticInput input;
        input.dataDirectory = dataDirectory();
        input.programDirectory = server::update::programDirectory();
        input.includePaths = includePaths;
        input.appVersion = version;
        input.snapshot = server_->snapshot();
        input.capabilities = "This computer controls another CamelPlayer and plays nothing itself.\n";
        server::writeDiagnosticBundle(pathFromUtf8(ownDiagnostics(file)), input);
    });
}

std::string ServerBridge::ownDevice() const {
    return remote_ ? remote_->device() : std::string();
}

std::string ServerBridge::serverVersion() const {
    return remote_ ? remote_->serverVersion() : std::string();
}

std::string ServerBridge::serverName() const {
    return remote_ ? remote_->serverName() : std::string();
}

std::string ServerBridge::reach() const {
    if (!access_) return {};
    auto port = access_->port();
    for (int i = 0; i < 30 && !port; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        port = access_->port();
    }
    std::string reach;
    if (port)
        for (const auto& address : server::lanAddresses())
            reach += (reach.empty() ? "" : ", ") + address + ":" + std::to_string(*port);
    return reach;
}

server::DevicePairing& ServerBridge::pairing() const {
    if (access_) return *access_;
    if (remote_) return *remote_;
    throw std::logic_error("no pairing");
}

DevicesOutcome ServerBridge::pairedDevices() const noexcept {
    return guarded({}, [&] {
        const auto own = ownDevice();
        std::vector<PairedDevice> devices;
        for (const auto& device : pairing().pairedDevices()) {
            const auto id = device.value("id", std::string());
            devices.push_back({id, device.value("name", std::string()), device.value("paired", int64_t{0}),
                               device.value("connected", false), device.value("zone", std::string()), !own.empty() && id == own});
        }
        return devices;
    });
}

PathOutcome ServerBridge::pairingCode() const noexcept {
    return guarded({}, [&] { return pairing().pairingCode(); });
}

DoneOutcome ServerBridge::revokeDevice(const std::string& device) const noexcept {
    return done([&] { pairing().revokeDevice(device); });
}

DoneOutcome ServerBridge::resetOwner() const noexcept {
    return done([&] { pairing().resetOwner(); });
}

DoneOutcome ServerBridge::codeRequired() const noexcept {
    return guarded({}, [&] { return pairing().codeRequired(); });
}

DoneOutcome ServerBridge::requireCode(bool required) const noexcept {
    return done([&] { pairing().requireCode(required); });
}

PathOutcome ServerBridge::renameDevice(const std::string& name) const noexcept {
    return guarded({}, [&] {
        if (!remote_) throw std::logic_error("this computer controls no other");
        const auto answer = remote_->renameDevice(name);
        return answer.contains("error") ? answer.value("suggestion", name) : std::string();
    });
}

ServerUpdateOutcome ServerBridge::serverUpdate() const noexcept {
    return guarded({}, [&] {
        if (!remote_) throw std::logic_error("this computer controls no other");
        const auto state = remote_->serverUpdate();
        ServerUpdate update;
        update.version = state.value("version", std::string());
        if (const auto release = state.find("release"); release != state.end() && release->is_object())
            update.release = release->value("version", std::string());
        update.administrator = state.value("administrator", false);
        update.playing = state.value("playing", Texts{});
        update.connected = state.value("connected", Texts{});
        return update;
    });
}

DoneOutcome ServerBridge::updateServer() const noexcept {
    return done([&] {
        if (!remote_) throw std::logic_error("this computer controls no other");
        remote_->updateServer();
    });
}

void ServerBridge::onUpdate(void* context, void (*quit)(void*)) const {
    if (access_)
        access_->setInstall([context, quit](const server::update::Release& release, const server::update::Prepared& prepared) {
            if (startUpdater(release, prepared).value) quit(context);
        });
}

FoldersOutcome ServerBridge::serverFolders(const std::string& path) const noexcept {
    return guarded({}, [&] { return server_->serverFolders(path); });
}

DspSummary ServerBridge::dspSummary(const server::SettingsDto& settings, uint32_t rate) const {
    auto shown = settings;
    if (shown.convolution.enabled && !shown.convolution.file.empty()) try {
            shown.convolution.file = utf8Of(server_->readableFile(shown.convolution.file));
        } catch (const std::exception& e) {
            log::warn("impulse response: %s", e.what());
        }
    return mac::dspSummary(shown, rate);
}

namespace {

std::filesystem::path tokensPath() {
    return dataDirectory() / "server-tokens";
}

server::RemoteServer::Options optionsFor(const ControlledServer& target) {
    server::RemoteServer::Options options;
    options.host = target.host;
    options.port = target.port;
    options.cache = dataDirectory() / "remote-cache";
    return options;
}

std::shared_ptr<server::IServer> reachControlled(Settings& own) {
    auto options = optionsFor(own.controlled);
    options.token = server::ServerTokens(tokensPath()).token(own.controlled.id).value_or("");
    options.ownSettings = settingsPath();
    const auto reach = [&]() -> std::shared_ptr<server::IServer> {
        try {
            return std::make_shared<server::RemoteServer>(options);
        } catch (const server::NotPaired&) {
            throw;
        } catch (const server::VersionMismatch&) {
            throw;
        } catch (const std::exception& e) {
            log::warn("control: %s:%u not reached: %s", options.host.c_str(), unsigned(options.port), e.what());
            return nullptr;
        }
    };
    if (auto server = reach()) return server;
    for (const auto& found : server::findServers(std::chrono::milliseconds(1500))) {
        if (found.announced.id != own.controlled.id) continue;
        own.controlled.host = options.host = found.address;
        own.controlled.port = options.port = found.announced.port;
        saveSettings(own);
        if (auto server = reach()) return server;
        break;
    }
    throw Unreached("the CamelPlayer controlled does not answer");
}

} // namespace

BridgeOutcome openServer() noexcept {
    return guarded({}, [] {
        if (auto own = readSettingsForTool(settingsPath()); own.role == Role::Control && !own.controlled.id.empty())
            return ServerBridge(reachControlled(own));
        auto server = server::createLocalServer();
        server::RemoteAccess::Options options;
        options.data = dataDirectory();
        options.name = server::computerName();
        options.appVersion = CAMEL_VERSION_STRING;
        options.programDirectory = server::update::programDirectory().parent_path();
        auto access = std::make_shared<server::RemoteAccess>(dynamic_cast<server::LocalServer&>(*server), options);
        return ServerBridge(server, access);
    });
}

BridgeOutcome openToUpdate() noexcept {
    return guarded({}, [] {
        const auto target = readSettingsForTool(settingsPath()).controlled;
        auto options = optionsFor(target);
        options.token = server::ServerTokens(tokensPath()).token(target.id).value_or("");
        options.anyVersion = true;
        return ServerBridge(std::make_shared<server::RemoteServer>(options));
    });
}

PairingOutcome pairWith(const ControlledServer& target, const std::string& name, const std::string& code) noexcept {
    return guarded({}, [&] {
        Pairing pairing{target};
        server::ServerTokens tokens(tokensPath());
        auto options = optionsFor(target);
        options.anyVersion = true;
        if (const auto kept = target.id.empty() ? std::nullopt : tokens.token(target.id)) {
            options.token = *kept;
            try {
                server::RemoteServer(options).shutdown();
                return pairing;
            } catch (const server::NotPaired&) {
                tokens.forget(target.id);
            }
        }
        try {
            const auto paired = server::RemoteServer::pair(target.host, target.port, name, code,
                                                           server::RemoteServer::introduction(dataDirectory(), target.id));
            options.token = paired.token;
            pairing.device = paired.device;
        } catch (const server::PairingRefused& e) {
            log::warn("pairing with %s: %s", target.host.c_str(), e.what());
            pairing.refused = e.code;
            pairing.suggestion = e.suggestion;
            pairing.until = e.until;
            return pairing;
        }
        server::RemoteServer probe(options);
        const auto hello = probe.hello();
        pairing.server.id = hello.at("server").value("id", std::string());
        pairing.server.name = hello.at("server").value("name", target.host);
        probe.shutdown();
        if (pairing.server.id == server::serverIdIn(dataDirectory()))
            pairing.refused = "self";
        else
            tokens.set(pairing.server.id, options.token);
        return pairing;
    });
}

FoundOutcome findComputers() noexcept {
    return guarded({}, [] {
        auto found = server::findServers(std::chrono::milliseconds(1500));
        const auto own = server::serverIdIn(dataDirectory());
        std::erase_if(found, [&](const server::FoundServer& s) { return s.announced.id == own; });
        std::ranges::sort(found, {}, [](const server::FoundServer& s) { return s.announced.name; });
        return found;
    });
}

std::string ownDiagnostics(const std::string& file) {
    const auto zip = pathFromUtf8(file);
    return utf8Of(zip.parent_path() / (zip.stem().string() + "-this-computer.zip"));
}

std::string computerName() {
    return server::computerName();
}

server::SettingsDto ownSettings() noexcept {
    try {
        return server::settingsDto(readSettingsForTool(settingsPath()));
    } catch (const std::exception&) {
        return server::settingsDto(newSettings());
    }
}

DoneOutcome saveRole(Role role, const ControlledServer& controlled) noexcept {
    return done([&] {
        auto own = readSettingsForTool(settingsPath());
        own.role = role;
        own.controlled = controlled;
        saveSettings(own);
    });
}

server::SettingsDto withOutput(const server::SettingsDto& settings, Backend backend, const std::string& id,
                               const server::DeviceCatalog& devices) {
    Settings changed = server::nativeSettings(settings);
    server::selectOutput(changed, backend, id, devices);
    return server::settingsDto(changed);
}

server::SettingsDto withGroupClock(const server::SettingsDto& settings, const std::string& zone, const std::string& clock) {
    Settings changed = server::nativeSettings(settings);
    server::setLocalGroupClock(changed, zone, clock);
    return server::settingsDto(changed);
}

OutputRows outputRows(const server::SettingsDto& settings, const server::DeviceCatalog& devices) {
    return server::outputRows(server::nativeSettings(settings), devices);
}

GroupRows groupRows(const server::Snapshot& snapshot, const server::ZoneSnapshot& zone) {
    return ui::groupRows(snapshot, outputRows(snapshot.settings, snapshot.devices), zone);
}

std::string errorKey(audio::ErrorCode code) {
    using enum audio::ErrorCode;
    switch (code) {
    case FileOpen:
        return "Error_FileOpen";
    case UnsupportedStream:
        return "Error_UnsupportedStream";
    case DecodeFailed:
        return "Error_DecodeFailed";
    case SeekFailed:
        return "Error_SeekFailed";
    case DeviceNotFound:
        return "Error_DeviceNotFound";
    case DeviceInUse:
        return "Error_DeviceInUse";
    case DeviceLost:
        return "Error_DeviceLost";
    case FormatNotSupported:
        return "Error_FormatNotSupported";
    case DriverError:
        return "Error_DriverError";
    case AccessDenied:
        return "Error_AccessDenied";
    case DeviceChanged:
        return "Error_DeviceChanged";
    case TooSlow:
        return "Error_TooSlow";
    case CannotKeepUp:
        return "Error_CannotKeepUp";
    case Other:
        break;
    }
    return "Error_Other";
}

std::string causeKey(server::FileDetails::Cause cause) {
    using enum server::FileDetails::Cause;
    return cause == Unsupported ? "Error_UnsupportedStream" : cause == Damaged ? "Error_DecodeFailed" : "Error_FileOpen";
}

std::string reasonKey(audio::ErrorCode code, const std::string& detail, Backend backend) {
    using enum audio::ErrorCode;
    if (backend == Backend::HQPlayer) {
        switch (code) {
        case DeviceInUse:
            return "Error_HQPlayerInUse";
        case DeviceLost:
        case DeviceNotFound:
            return "Error_HQPlayerLost";
        case DriverError:
            return "Error_HQPlayerOutput";
        case AccessDenied:
            return "Error_HQPlayerNetworkControl";
        default:
            return {};
        }
    }
    if (!isNetworkPlayer(backend)) return code == DriverError && detail == audio::kDeviceRunsFast ? "Error_DeviceRunsFast" : "";
    switch (code) {
    case DeviceInUse:
        return "Error_PlayerInUse";
    case DeviceLost:
        return "Error_PlayerLost";
    case DriverError:
        return "Error_PlayerDidNotPlay";
    case AccessDenied:
        return detail == server::airplay::kNotAllowedOnReceiver ? "Error_ReceiverNotAllowed"
               : detail == server::airplay::kMacRefused         ? "Error_MacRefuses"
                                                                : "Error_ReceiverRefuses";
    case DeviceChanged:
        return "Error_ReceiverRegrouped";
    default:
        return {};
    }
}

server::QueueEntry entryAt(const server::QueueEntries& entries, int64_t place) {
    return entries[size_t(place)];
}

EntryIds entryIds(const server::QueueEntries& entries) {
    EntryIds ids;
    ids.reserve(entries.size());
    for (const auto& entry : entries) ids.push_back(entry.id);
    return ids;
}

bool holds(const server::QueueEntries& entries, const Ids& files) {
    Ids queued;
    for (const auto& entry : entries)
        if (!entry.automatic) queued.push_back(entry.file);
    return queued == files;
}

int64_t placeOf(const server::QueueEntries& entries, uint64_t entry) {
    const auto found = std::ranges::find(entries, entry, &server::QueueEntry::id);
    return found == entries.end() ? -1 : found - entries.begin();
}

PlayingTrack playingTrack(const server::Snapshot& snapshot) {
    if (snapshot.playback.state == server::PlaybackState::Stopped) return {};
    for (const auto& entry : snapshot.queue.entries)
        if (entry.id == snapshot.queueEntryId)
            return {entry.file, entry.albumId, snapshot.playback.state == server::PlaybackState::Paused, entry.album};
    return {};
}

std::string formatLabel(const server::LibraryAlbumFormat& format) {
    audio::AudioFormat known{};
    const bool named = audio::formatFromId(format.format, known);
    const auto text = ui::formatText(named ? std::optional(known) : std::nullopt, format.sampleRate, format.bitsPerSample);
    return utf8Of(std::filesystem::path(text));
}

std::string playingFormat(audio::AudioFormat format, const audio::SourceInfo& source, Kbps kbps) {
    return utf8Of(std::filesystem::path(ui::nowPlayingFormat(format, source, kbps)));
}

std::string dataFolder() {
    return utf8Of(dataDirectory());
}

void startLogs() noexcept {
    try {
        installCrashDumps(dataDirectory() / "crashdumps");
        log::init(dataDirectory() / "logs", "CamelPlayer");
        log::info("CamelPlayer starting");
    } catch (...) {
    }
}

void logLine(const std::string& line) noexcept {
    log::info("%s", line.c_str());
}

bool measuring() noexcept {
    return measure::measuring();
}

void logMeasured(const std::string& what) noexcept {
    if (measure::measuring()) log::info("measure: %s %.0f ms after process start", what.c_str(), measure::sinceProcessStart());
}

void logStopped() noexcept {
    log::info("CamelPlayer stopped");
}

} // namespace camel::mac
