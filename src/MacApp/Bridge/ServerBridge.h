// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "ControlPoint/AccentShades.h"
#include "ControlPoint/DitherDepth.h"
#include "ControlPoint/GroupRows.h"
#include "ControlPoint/NowPlaying.h"
#include "ControlPoint/OwnWork.h"
#include "ControlPoint/QueueUndo.h"
#include "MacApp/Bridge/SettingsBridge.h"
#include "OutputBridge/OutputChoices.h"
#include "Server/Api/ServerApi.h"
#include "Server/Playback/Outputs.h"
#include "Server/Remote/Discovery.h"

namespace camel::server {
class DevicePairing;
class RemoteAccess;
class RemoteServer;
} // namespace camel::server

namespace camel::mac {

enum class FaultKind : uint8_t {
    None,
    Cancelled,
    Changed,
    Newer,
    LibraryBusy,
    SettingsBusy,
    Unreached,
    NotPaired,
    ServerTooOld,
    ThisTooOld,
    Other
};

struct Fault {
    FaultKind kind = FaultKind::None;
    std::string detail;
    std::string why;
};

template <class T> struct Outcome {
    std::optional<T> value;
    Fault fault;
};

using StampOutcome = Outcome<server::CommandStamp>;
using TrackRowsOutcome = Outcome<server::LibraryTrackRowPage>;
using MonthsOutcome = Outcome<std::vector<server::PlayedMonth>>;
using TracksOutcome = Outcome<server::LibraryTrackPage>;
using AlbumsOutcome = Outcome<server::LibraryAlbumPage>;
using GroupsOutcome = Outcome<server::LibraryGroupPage>;
using SearchOutcome = Outcome<server::LibrarySearchResults>;
using PlaylistOutcome = Outcome<server::PlaylistPage>;
using PathOutcome = Outcome<std::string>;
using RootsOutcome = Outcome<std::vector<server::LibraryRootInfo>>;
using InitialsOutcome = Outcome<std::vector<server::LibraryInitial>>;
using CreditsOutcome = Outcome<std::vector<std::vector<server::LibraryNamePart>>>;
using AlbumOutcome = Outcome<server::LibraryAlbumDetail>;
using ArtistOutcome = Outcome<server::LibraryArtistPage>;
using PictureOutcome = Outcome<server::ArtistPicture>;
using LyricsOutcome = Outcome<server::Lyrics>;
using HealthOutcome = Outcome<server::LibraryHealth>;
using FolderOutcome = Outcome<server::LibraryFolderListing>;
using TrackListOutcome = Outcome<std::vector<server::LibraryTrackRow>>;
using IdsOutcome = Outcome<std::vector<int64_t>>;
using TextsOutcome = Outcome<std::vector<std::string>>;
using StatisticsOutcome = Outcome<server::PlayStatistics>;
using DetailsOutcome = Outcome<server::FileDetails>;
using MergeOutcome = Outcome<std::vector<server::LibraryAlbumInFolder>>;
using PlaylistsOutcome = Outcome<std::vector<server::PlaylistSummary>>;
using PreviewOutcome = Outcome<server::SelectionPreview>;
using ChangeOutcome = Outcome<server::PlaylistChange>;
using NumberOutcome = Outcome<int64_t>;
using DoneOutcome = Outcome<bool>;
using PeaksOutcome = Outcome<std::vector<uint8_t>>;
using ListenBrainzOutcome = Outcome<server::ListenBrainzStatus>;
using ContentsOutcome = Outcome<server::LibraryRootContents>;
using ScanStartOutcome = Outcome<server::LibraryScanStart>;
using ScanOutcome = Outcome<server::LibraryScanProgress>;
using LoudnessOutcome = Outcome<server::LoudnessProgress>;
using FileCheckOutcome = Outcome<server::FileCheckProgress>;
using ProblemsOutcome = Outcome<std::vector<server::FileProblem>>;

using Ids = std::vector<int64_t>;
using Texts = std::vector<std::string>;
using EntryIds = std::vector<uint64_t>;
using OutputRows = std::vector<server::OutputRow>;
using GroupRows = std::vector<ui::GroupRow>;
using Sources = std::vector<server::PlaylistSource>;

struct AlbumFixes {
    int64_t merged = 0;
    bool split = false;
};
using FixesOutcome = Outcome<AlbumFixes>;

using Kbps = std::optional<uint32_t>;
using Revision = std::optional<uint64_t>;
using FolderId = std::optional<int64_t>;
using GroupFilter = std::optional<server::LibraryGroupFilter>;

struct ImpulseAbout {
    std::string problem;
    uint32_t channels = 0;
    uint64_t frames = 0;
    std::vector<uint32_t> rates;
    uint32_t convertedFrom = 0;
};
using ImpulseOutcome = Outcome<ImpulseAbout>;

struct PairedDevice {
    std::string id, name;
    int64_t paired = 0;
    bool connected = false;
    std::string zone;
    bool own = false;
};
using DevicesOutcome = Outcome<std::vector<PairedDevice>>;
using FoldersOutcome = Outcome<std::vector<server::ServerFolder>>;

struct ServerUpdate {
    std::string version, release;
    bool administrator = false;
    Texts playing, connected;
};
using ServerUpdateOutcome = Outcome<ServerUpdate>;

enum class LinkState : uint8_t { Connected, Lost, Refused, ServerTooOld, ThisTooOld };

class ServerBridge {
public:
    explicit ServerBridge(std::shared_ptr<server::IServer> server, std::shared_ptr<server::RemoteAccess> access = nullptr);

    StampOutcome submit(const server::Command& command) const noexcept;
    server::Snapshot snapshot() const { return server_->snapshot(); }
    void listen(void* context, void (*event)(void* context, const server::Snapshot* snapshot)) const;
    void shutdown() const;

    bool filesHere() const { return server_->filesHere(); }
    bool serves(const std::string& feature) const { return server_->serves(feature); }
    LinkState linkState() const { return LinkState(server_->link()); }
    std::string ownDevice() const;
    std::string serverVersion() const;
    std::string serverName() const;
    std::string reach() const;
    DevicesOutcome pairedDevices() const noexcept;
    PathOutcome pairingCode() const noexcept;
    DoneOutcome revokeDevice(const std::string& device) const noexcept;
    DoneOutcome resetOwner() const noexcept;
    DoneOutcome codeRequired() const noexcept;
    DoneOutcome requireCode(bool required) const noexcept;
    PathOutcome renameDevice(const std::string& name) const noexcept;
    ServerUpdateOutcome serverUpdate() const noexcept;
    DoneOutcome updateServer() const noexcept;
    void onUpdate(void* context, void (*quit)(void* context)) const;
    FoldersOutcome serverFolders(const std::string& path) const noexcept;
    DspSummary dspSummary(const server::SettingsDto& settings, uint32_t rate) const;

    TrackRowsOutcome trackRows(server::TrackSort sort, bool descending, const GroupFilter& filter, int64_t offset, int64_t limit,
                               Revision revision, const server::CancellationToken& token) const noexcept;
    TrackRowsOutcome smartTracks(server::SmartList list, int64_t offset, int64_t limit, Revision revision,
                                 const server::CancellationToken& token) const noexcept;
    MonthsOutcome playedMonths(const server::CancellationToken& token) const noexcept;
    TrackRowsOutcome monthTracks(const std::string& monthStart, int64_t offset, int64_t limit, Revision revision,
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
    InitialsOutcome albumInitials(server::AlbumSort sort, bool descending, const server::CancellationToken& token) const noexcept;
    InitialsOutcome groupInitials(server::LibraryGroupField field, const server::CancellationToken& token) const noexcept;
    NumberOutcome albumPosition(server::AlbumSort sort, bool descending, const GroupFilter& filter, int64_t album,
                                const server::CancellationToken& token) const noexcept;
    NumberOutcome trackPosition(server::TrackSort sort, bool descending, const GroupFilter& filter, int64_t file,
                                const server::CancellationToken& token) const noexcept;
    CreditsOutcome creditParts(const Texts& credits, const server::CancellationToken& token) const noexcept;
    AlbumOutcome album(int64_t album, const server::CancellationToken& token) const noexcept;
    ArtistOutcome artist(const server::LibraryGroupFilter& artist, const server::CancellationToken& token) const noexcept;
    TextsOutcome albumTrackPaths(const Ids& albums, const server::CancellationToken& token) const noexcept;
    FolderOutcome browseFolder(FolderId folder, const server::CancellationToken& token) const noexcept;
    TrackListOutcome folderTracks(int64_t folder, const server::CancellationToken& token) const noexcept;
    TrackListOutcome folderTracksFrom(int64_t track, const server::CancellationToken& token) const noexcept;
    IdsOutcome fileFolders(int64_t file) const noexcept;
    HealthOutcome libraryHealth(const server::CancellationToken& token) const noexcept;
    DoneOutcome hideDuplicates(int64_t keep, const Ids& hide) const noexcept;
    DoneOutcome showDuplicates(const Ids& tracks) const noexcept;
    DoneOutcome waitIdle() const noexcept;

    PictureOutcome artistPicture(const std::string& name, bool lookUp, const server::CancellationToken& token) const noexcept;
    LyricsOutcome lyrics(const std::string& path) const noexcept;
    StatisticsOutcome playStatistics(const server::PlayStatisticsQuery& query,
                                     const server::CancellationToken& token) const noexcept;
    DetailsOutcome fileDetails(const std::string& path) const noexcept;
    PathOutcome keepFile(const std::string& file) const noexcept;
    ImpulseOutcome impulse(const std::string& file, uint32_t rate) const noexcept;
    PictureOutcome setArtistPicture(const std::string& name, const std::string& file) const noexcept;
    PictureOutcome removeArtistPicture(const std::string& name) const noexcept;
    PictureOutcome chooseArtist(const std::string& name, const std::string& mbid,
                                const server::CancellationToken& token) const noexcept;

    FixesOutcome albumFixes(int64_t album) const noexcept;
    MergeOutcome mergeCandidates(int64_t album, const server::CancellationToken& token) const noexcept;
    DoneOutcome mergeAlbums(int64_t main, const Ids& others) const noexcept;
    DoneOutcome unmergeAlbum(int64_t album) const noexcept;
    DoneOutcome splitTracks(const Ids& tracks, const std::string& title) const noexcept;
    DoneOutcome undoSplit(int64_t album) const noexcept;
    DoneOutcome setDisc(const Ids& tracks, int64_t disc) const noexcept;

    PlaylistsOutcome playlists() const noexcept;
    PlaylistOutcome playlistItems(int64_t playlist, int64_t offset, int64_t limit) const noexcept;
    PreviewOutcome previewSelection(const Sources& sources, const server::CancellationToken& token) const noexcept;
    ChangeOutcome createPlaylist(const std::string& name, const Sources& sources) const noexcept;
    ChangeOutcome addToPlaylist(int64_t playlist, const Sources& sources) const noexcept;
    ChangeOutcome editPlaylist(const server::PlaylistEdit& edit) const noexcept;
    DoneOutcome undoPlaylist(const server::PlaylistUndo& undo) const noexcept;
    ChangeOutcome importPlaylist(const std::string& file) const noexcept;
    DoneOutcome exportPlaylist(int64_t playlist, const std::string& file) const noexcept;
    ChangeOutcome saveQueue(const std::string& name, const std::string& zone) const noexcept;
    PeaksOutcome waveform(const std::string& file) const noexcept;

    PathOutcome artwork(const server::ArtworkRequest& request, const server::CancellationToken& token) const noexcept;
    RootsOutcome libraryRoots() const noexcept;
    ContentsOutcome rootContents(int64_t root) const noexcept;
    DoneOutcome setOneAtATime(int64_t root, bool oneAtATime) const noexcept;
    ScanStartOutcome scanNow(FolderId folder) const noexcept;
    ScanOutcome scanProgress() const noexcept;
    LoudnessOutcome loudnessProgress() const noexcept;
    DoneOutcome rereadLibrary() const noexcept;
    DoneOutcome clearCovers() const noexcept;
    FileCheckOutcome fileCheck() const noexcept;
    ProblemsOutcome fileProblems() const noexcept;
    DoneOutcome checkFiles(bool start) const noexcept;
    DoneOutcome checkFilesMonthly(bool monthly) const noexcept;
    DoneOutcome writeDiagnostics(const std::string& file, bool includePaths, const std::string& version) const noexcept;
    server::DiscordStatus discordStatus() const { return server_->discordStatus(); }
    void setDiscordTexts(const server::DiscordTexts& texts) const { server_->setDiscordTexts(texts); }
    ListenBrainzOutcome listenBrainz() const noexcept;
    ListenBrainzOutcome connectListenBrainz(const std::string& token) const noexcept;
    server::DataRecovery dataRecovery() const noexcept;

private:
    std::shared_ptr<server::IServer> server_;
    std::shared_ptr<server::RemoteAccess> access_;
    std::shared_ptr<server::RemoteServer> remote_;
    server::DevicePairing& pairing() const;
    struct Listener;
    std::shared_ptr<Listener> listener_;
};

using BridgeOutcome = Outcome<ServerBridge>;
BridgeOutcome openServer() noexcept;
BridgeOutcome openToUpdate() noexcept;

struct Pairing {
    ControlledServer server;
    std::string refused, suggestion, device;
    int64_t until = 0;
};
using PairingOutcome = Outcome<Pairing>;
PairingOutcome pairWith(const ControlledServer& target, const std::string& name, const std::string& code) noexcept;
using FoundOutcome = Outcome<std::vector<server::FoundServer>>;
FoundOutcome findComputers() noexcept;
std::string computerName();
server::SettingsDto ownSettings() noexcept;
DoneOutcome saveRole(Role role, const ControlledServer& controlled) noexcept;

server::SettingsDto withOutput(const server::SettingsDto& settings, Backend backend, const std::string& id,
                               const server::DeviceCatalog& devices);
server::SettingsDto withGroupClock(const server::SettingsDto& settings, const std::string& zone, const std::string& clock);
OutputRows outputRows(const server::SettingsDto& settings, const server::DeviceCatalog& devices);
GroupRows groupRows(const server::Snapshot& snapshot, const server::ZoneSnapshot& zone);
std::string errorKey(audio::ErrorCode code);
std::string reasonKey(audio::ErrorCode code, const std::string& detail, Backend backend);
std::string causeKey(server::FileDetails::Cause cause);
server::QueueEntry entryAt(const server::QueueEntries& entries, int64_t place);
inline std::string pathOf(const server::QueueEntry& entry) {
    return entry.source.pathUtf8();
}
inline std::vector<audio::DspNode> dspOrder(const server::SettingsDto& settings) {
    return {settings.dspOrder.begin(), settings.dspOrder.end()};
}
EntryIds entryIds(const server::QueueEntries& entries);
bool holds(const server::QueueEntries& entries, const Ids& files);
int64_t placeOf(const server::QueueEntries& entries, uint64_t entry);
inline double quietestDb() {
    return VolumeSettings::kMinDb;
}
inline std::string backendText(Backend backend) {
    return backendName(backend);
}
inline std::string formatText(audio::AudioFormat format) {
    return audio::formatName(format);
}
std::string playingFormat(audio::AudioFormat format, const audio::SourceInfo& source, Kbps kbps);
inline std::string decoderText() {
    return audio::kDecoderName;
}
inline std::optional<ui::Rgb> accent(const std::string& color) {
    return ui::parseAccent(color);
}
inline std::optional<ui::Rgb> chosenAccent(const server::SettingsDto& settings) {
    return accent(settings.accentColor);
}
struct PlayingTrack {
    int64_t file = 0, album = 0;
    bool paused = false;
    std::string albumTitle;
};
PlayingTrack playingTrack(const server::Snapshot& snapshot);
inline Texts initialLabels() {
    return server::libraryInitialLabels();
}
std::string formatLabel(const server::LibraryAlbumFormat& format);
std::string dataFolder();
std::string ownDiagnostics(const std::string& file);
void startLogs() noexcept;
void logLine(const std::string& line) noexcept;
void logStopped() noexcept;
bool measuring() noexcept;
void logMeasured(const std::string& what) noexcept;

} // namespace camel::mac
