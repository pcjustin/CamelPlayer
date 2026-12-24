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

// Changed: the library changed since the listing's revision. Newer: a newer CamelPlayer wrote the data. LibraryBusy and
// SettingsBusy: the file cannot be opened right now, and trying again may do. Unreached to ThisTooOld: the CamelPlayer
// this Mac controls does not answer, no longer knows this Mac, or shares no API version with it, its own in `detail`.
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
    std::string detail; // in English, for the log
    std::string why;    // the resource key of what the windows say of Other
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

// What was changed by hand about an album: how many were merged into it, and whether tracks were split from or to it.
struct AlbumFixes {
    int64_t merged = 0;
    bool split = false;
};
using FixesOutcome = Outcome<AlbumFixes>;

using Kbps = std::optional<uint32_t>;
using Revision = std::optional<uint64_t>;
using FolderId = std::optional<int64_t>;
using GroupFilter = std::optional<server::LibraryGroupFilter>;

// An impulse response at the playing rate, or the resource key of why it cannot be used.
struct ImpulseAbout {
    std::string problem;
    uint32_t channels = 0; // 1, 2 or 4
    uint64_t frames = 0;
    std::vector<uint32_t> rates;
    uint32_t convertedFrom = 0; // 0 when the file holds the rate
};
using ImpulseOutcome = Outcome<ImpulseAbout>;

// A computer that may control this CamelPlayer, or the one it controls.
struct PairedDevice {
    std::string id, name;
    int64_t paired = 0; // ms since 1970
    bool connected = false;
    std::string zone; // the one it follows while connected
    bool own = false; // this Mac, on the CamelPlayer it controls
};
using DevicesOutcome = Outcome<std::vector<PairedDevice>>;
using FoldersOutcome = Outcome<std::vector<server::ServerFolder>>;

// What an update of the CamelPlayer controlled would be; an empty release is none.
struct ServerUpdate {
    std::string version, release;
    bool administrator = false;
    Texts playing, connected;
};
using ServerUpdateOutcome = Outcome<ServerUpdate>;

// How the connection to the CamelPlayer controlled stands; the own Server is always connected.
enum class LinkState : uint8_t { Connected, Lost, Refused, ServerTooOld, ThisTooOld };

// Copies share one Server. Every call may come from any thread; the library's wait on the disk.
class ServerBridge {
public:
    explicit ServerBridge(std::shared_ptr<server::IServer> server, std::shared_ptr<server::RemoteAccess> access = nullptr);

    StampOutcome submit(const server::Command& command) const noexcept;
    server::Snapshot snapshot() const { return server_->snapshot(); }
    // `event` runs on the Server's worker with `context`, and not for one that moves only the position. A null `event`
    // ends it; none runs once this returns.
    void listen(void* context, void (*event)(void* context, const server::Snapshot* snapshot)) const;
    void shutdown() const;

    // Another computer's CamelPlayer is controlled while false: its files, library and outputs are there.
    bool filesHere() const { return server_->filesHere(); }
    bool serves(const std::string& feature) const { return server_->serves(feature); }
    LinkState linkState() const { return LinkState(server_->link()); }
    // Of the CamelPlayer controlled, empty for the own one: this Mac's ID there, its version, and its name.
    std::string ownDevice() const;
    std::string serverVersion() const;
    std::string serverName() const;
    // The addresses other computers reach this one at, as "192.168.1.5:9440, ..."; empty while it is not served, which
    // is waited for, as it begins a moment after the setting.
    std::string reach() const;
    DevicesOutcome pairedDevices() const noexcept;
    PathOutcome pairingCode() const noexcept;
    DoneOutcome revokeDevice(const std::string& device) const noexcept;
    DoneOutcome resetOwner() const noexcept;
    // This Mac's name on the CamelPlayer controlled: empty once taken, or a free one when another device has it.
    PathOutcome renameDevice(const std::string& name) const noexcept;
    // Update Server, from here and to here: `quit` runs on a thread of the Server once the updater waits for this app.
    ServerUpdateOutcome serverUpdate() const noexcept;
    DoneOutcome updateServer() const noexcept;
    void onUpdate(void* context, void (*quit)(void* context)) const;
    // The folders of the computer that plays: an empty path gives where they begin.
    FoldersOutcome serverFolders(const std::string& path) const noexcept;
    DspSummary dspSummary(const server::SettingsDto& settings, uint32_t rate) const;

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
    InitialsOutcome albumInitials(server::AlbumSort sort, bool descending, const server::CancellationToken& token) const noexcept;
    InitialsOutcome groupInitials(server::LibraryGroupField field, const server::CancellationToken& token) const noexcept;
    // Where the album or the file's track stands in albums() or trackRows(); -1 when it is not listed.
    NumberOutcome albumPosition(server::AlbumSort sort, bool descending, const GroupFilter& filter, int64_t album,
                                const server::CancellationToken& token) const noexcept;
    NumberOutcome trackPosition(server::TrackSort sort, bool descending, const GroupFilter& filter, int64_t file,
                                const server::CancellationToken& token) const noexcept;
    CreditsOutcome creditParts(const Texts& credits, const server::CancellationToken& token) const noexcept;
    AlbumOutcome album(int64_t album, const server::CancellationToken& token) const noexcept;
    ArtistOutcome artist(const server::LibraryGroupFilter& artist, const server::CancellationToken& token) const noexcept;
    TextsOutcome albumTrackPaths(const Ids& albums, const server::CancellationToken& token) const noexcept;
    // No folder: the library folders.
    FolderOutcome browseFolder(FolderId folder, const server::CancellationToken& token) const noexcept;
    TrackListOutcome folderTracks(int64_t folder, const server::CancellationToken& token) const noexcept;
    TrackListOutcome folderTracksFrom(int64_t track, const server::CancellationToken& token) const noexcept;
    IdsOutcome fileFolders(int64_t file) const noexcept;
    HealthOutcome libraryHealth(const server::CancellationToken& token) const noexcept;
    DoneOutcome hideDuplicates(int64_t keep, const Ids& hide) const noexcept;
    DoneOutcome showDuplicates(const Ids& tracks) const noexcept;
    // Once every command before it was carried out.
    DoneOutcome waitIdle() const noexcept;

    // `lookUp` searches for one not found yet, also online where allowed.
    PictureOutcome artistPicture(const std::string& name, bool lookUp, const server::CancellationToken& token) const noexcept;
    LyricsOutcome lyrics(const std::string& path) const noexcept;
    StatisticsOutcome playStatistics(const server::PlayStatisticsQuery& query,
                                     const server::CancellationToken& token) const noexcept;
    DetailsOutcome fileDetails(const std::string& path) const noexcept;
    // `file` of this computer where the Server can read it; and what the impulse response the settings name holds at `rate`.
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
    // 0 gives back the disc of the tags or folders.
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
    // The zone's queue, or with an empty `zone` the selected zone's.
    ChangeOutcome saveQueue(const std::string& name, const std::string& zone) const noexcept;
    // No value and no fault until it is made.
    PeaksOutcome waveform(const std::string& file) const noexcept;

    // The thumbnail's file; no value and no fault when there is no picture.
    PathOutcome artwork(const server::ArtworkRequest& request, const server::CancellationToken& token) const noexcept;
    RootsOutcome libraryRoots() const noexcept;
    // What goes with the folder when it is removed.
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
    // Nothing when another computer's cannot be asked.
    server::DataRecovery dataRecovery() const noexcept;

private:
    std::shared_ptr<server::IServer> server_;
    std::shared_ptr<server::RemoteAccess> access_; // of the own Server
    std::shared_ptr<server::RemoteServer> remote_; // server_, while another computer is controlled
    server::DevicePairing& pairing() const;
    struct Listener;
    std::shared_ptr<Listener> listener_;
};

using BridgeOutcome = Outcome<ServerBridge>;
// This Mac's own Server, or the one it controls, as its settings say (docs/Plan.md §17.8).
BridgeOutcome openServer() noexcept;

// What pairing came to: the CamelPlayer as it names itself, or why it refused, "codeNeeded", "wrongCode", "stopped"
// (until `until`), "nameTaken" (`suggestion` is free) or "self" for this Mac's own, `device` to be revoked there.
struct Pairing {
    ControlledServer server;
    std::string refused, suggestion, device;
    int64_t until = 0;
};
using PairingOutcome = Outcome<Pairing>;
// One this Mac paired with before, or that trusts it, needs no code.
PairingOutcome pairWith(const ControlledServer& target, const std::string& name, const std::string& code) noexcept;
using FoundOutcome = Outcome<std::vector<server::FoundServer>>;
// The CamelPlayers on the network, by name, this Mac's own aside; about 1.5 s.
FoundOutcome findComputers() noexcept;
std::string computerName();
// The settings as the file has them, a new installation's when it cannot be read, for before the Server opens and for a
// start that did not reach the CamelPlayer controlled.
server::SettingsDto ownSettings() noexcept;
DoneOutcome saveRole(Role role, const ControlledServer& controlled) noexcept;

// `settings` with that output in use.
server::SettingsDto withOutput(const server::SettingsDto& settings, Backend backend, const std::string& id,
                               const server::DeviceCatalog& devices);
// `settings` with that member the clock of the zone's group.
server::SettingsDto withGroupClock(const server::SettingsDto& settings, const std::string& zone, const std::string& clock);
OutputRows outputRows(const server::SettingsDto& settings, const server::DeviceCatalog& devices);
// The other outputs the zone can play with.
GroupRows groupRows(const server::Snapshot& snapshot, const server::ZoneSnapshot& zone);
// The resource key of what failed, and of the reason a player or a known device gives for it, empty for none.
std::string errorKey(audio::ErrorCode code);
std::string reasonKey(audio::ErrorCode code, const std::string& detail, Backend backend);
std::string causeKey(server::FileDetails::Cause cause);
// The accessors below give copies, as Swift takes no reference to what a C++ container holds.
server::QueueEntry entryAt(const server::QueueEntries& entries, int64_t place);
inline std::string pathOf(const server::QueueEntry& entry) {
    return entry.source.pathUtf8();
}
inline std::vector<audio::DspNode> dspOrder(const server::SettingsDto& settings) {
    return {settings.dspOrder.begin(), settings.dspOrder.end()};
}
EntryIds entryIds(const server::QueueEntries& entries);
// Whether the queue holds these library files and no others, those autoplay added aside.
bool holds(const server::QueueEntries& entries, const Ids& files);
// The place of the entry in the queue; -1 when it is not there.
int64_t placeOf(const server::QueueEntries& entries, uint64_t entry);
// Swift does not see a class's static constexpr double.
inline double quietestDb() {
    return VolumeSettings::kMinDb;
}
inline std::string backendText(Backend backend) {
    return backendName(backend);
}
inline std::string formatText(audio::AudioFormat format) {
    return audio::formatName(format);
}
// "FLAC · 24-bit / 96 kHz"; a lossy format with its bitrate in place of its depth, once known.
std::string playingFormat(audio::AudioFormat format, const audio::SourceInfo& source, Kbps kbps);
inline std::string decoderText() {
    return audio::kDecoderName;
}
// The color "#RRGGBB" names.
inline std::optional<ui::Rgb> accent(const std::string& color) {
    return ui::parseAccent(color);
}
// The accent color chosen in the settings; none follows the Mac's.
inline std::optional<ui::Rgb> chosenAccent(const server::SettingsDto& settings) {
    return accent(settings.accentColor);
}
// The library track the queue is on, until playback stops; 0 for none.
struct PlayingTrack {
    int64_t file = 0, album = 0;
    bool paused = false;
    std::string albumTitle;
};
PlayingTrack playingTrack(const server::Snapshot& snapshot);
// Every initial of a jump bar, in order.
inline Texts initialLabels() {
    return server::libraryInitialLabels();
}
// An album's format badge, as "FLAC · 16-bit / 44.1 kHz".
std::string formatLabel(const server::LibraryAlbumFormat& format);
std::string dataFolder();
// Where a Control point's bundle puts this Mac's own part.
std::string ownDiagnostics(const std::string& file);
// The program's log and crash reports, kept in the data folder's logs and crashdumps; once, before openServer().
void startLogs() noexcept;
void logLine(const std::string& line) noexcept;
void logStopped() noexcept;
// docs/Plan.md §12.1's measurements, while CAMELPLAYER_MEASURE is set.
bool measuring() noexcept;
void logMeasured(const std::string& what) noexcept;

} // namespace camel::mac
