// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "MacApp/Bridge/ServerBridge.h"

#include <exception>
#include <fstream>
#include <iterator>
#include <mutex>
#include <stdexcept>

#include "Common/platform/Paths.h"
#include "Common/util/CrashDump.h"
#include "Common/util/Log.h"
#include "ControlPoint/FormatText.h"
#include "ControlPoint/SnapshotForward.h"
#include "Engine/ImpulseResponse.h"
#include "Server/Artwork/ArtworkProvider.h"
#include "Server/Library/LibraryStore.h"
#include "OutputBridge/PaceCheck.h"
#include "Server/Network/AirPlay.h"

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

template <class Call> DoneOutcome done(const Call& call) noexcept {
    return guarded({}, [&] {
        call();
        return true;
    });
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

PlaylistOutcome ServerBridge::playlistItems(int64_t playlist, int64_t offset, int64_t limit) const noexcept {
    return guarded({}, [&] { return server_->playlistItems(playlist, offset, limit); });
}

PathOutcome ServerBridge::artwork(const server::ArtworkRequest& request,
                                     const server::CancellationToken& token) const noexcept {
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
    return done([&] { server_->writeDiagnosticBundle(pathFromUtf8(file), includePaths, version); });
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

std::string reasonKey(audio::ErrorCode code, const std::string& detail, Backend backend) {
    using enum audio::ErrorCode;
    if (backend == Backend::HQPlayer) {
        switch (code) {
        case DeviceInUse:
            return "Error_HQPlayerInUse";
        case DeviceLost:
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
    } catch (...) { // it plays without them
    }
}

void logLine(const std::string& line) noexcept {
    log::info("%s", line.c_str());
}

void logStopped() noexcept {
    log::info("CamelPlayer stopped");
}

} // namespace camel::mac
