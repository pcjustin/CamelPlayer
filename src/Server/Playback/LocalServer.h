// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include "Server/Api/ServerApi.h"
#include "Server/Library/LibraryStore.h"
#include "Server/Network/AirPlayFinder.h"
#include "Server/Network/HQPlayer.h"
#include "Server/Network/PlayerFinder.h"
#include "Engine/PlaybackEngine.h"

namespace camel::server {

// The local devices a device scan finds.
struct LocalDevices {
    std::vector<audio::DeviceEntry> wasapi, asio, ks;
    std::string defaultWasapi;
    std::vector<audio::DeviceEntry> coreaudio;
    std::string defaultCoreAudio;
};

class LocalServer final : public IServer {
public:
    // An existing settings directory also hosts library.db; an omitted or missing directory disables the library.
    explicit LocalServer(const Settings& settings, std::filesystem::path settingsFile = {},
                         audio::OutputFactory factory = audio::createOutput);
    ~LocalServer() override;
    CommandStamp submit(Command command) override;
    Snapshot snapshot() const override;
    void setListener(std::function<void(const Event&)> listener) override;
    // Every event also goes to each observer, as to the listener, until it is removed: the Server API's connections
    // (docs/Plan.md §17.8). An observer runs on the Server worker and must not block.
    uint64_t addObserver(std::function<void(const Event&)> observer);
    void removeObserver(uint64_t id);
    void waitIdle() override;
    void shutdown() override;
    LibraryTrackPage browseTracks(int64_t offset, int64_t limit, std::optional<uint64_t> revision,
                                  const CancellationToken& token = {}) const override;
    LibraryTrackPage searchTracks(std::string query, int64_t offset, int64_t limit, std::optional<uint64_t> revision,
                                  const CancellationToken& token = {}) const override;
    LibrarySearchResults searchLibrary(std::string query, int64_t offset, int64_t limit, std::optional<uint64_t> revision,
                                       const CancellationToken& token = {}, bool totals = true) const override;
    PlayStatistics playStatistics(const PlayStatisticsQuery& query, const CancellationToken& token = {}) const override;
    void rereadLibrary() override;
    void clearArtworkCache() override;
    LibraryAlbumPage recentlyPlayedAlbums(int64_t offset, int64_t limit, const CancellationToken& token = {}) const override;
    LibraryAlbumPage browseAlbums(AlbumSort sort, const std::optional<LibraryGroupFilter>& filter, int64_t offset, int64_t limit,
                                  std::optional<uint64_t> revision, const CancellationToken& token = {},
                                  bool descending = false) const override;
    LibraryGroupPage browseGroups(LibraryGroupField field, bool favoritesOnly, int64_t offset, int64_t limit,
                                  std::optional<uint64_t> revision, const CancellationToken& token = {}) const override;
    std::vector<LibraryInitial> groupInitials(LibraryGroupField field, const CancellationToken& token = {}) const override;
    std::vector<LibraryInitial> albumInitials(AlbumSort sort, const CancellationToken& token = {},
                                              bool descending = false) const override;
    std::vector<std::vector<LibraryNamePart>> creditParts(const std::vector<std::string>& credits,
                                                          const CancellationToken& token = {}) const override;
    LibraryTrackRowPage browseTrackRows(TrackSort sort, bool descending, const std::optional<LibraryGroupFilter>& filter,
                                        int64_t offset, int64_t limit, std::optional<uint64_t> revision,
                                        const CancellationToken& token = {}) const override;
    std::optional<int64_t> albumPosition(AlbumSort sort, const std::optional<LibraryGroupFilter>& filter, bool favorites,
                                         int64_t album, const CancellationToken& token = {},
                                         bool descending = false) const override;
    std::optional<int64_t> trackRowPosition(TrackSort sort, bool descending, const std::optional<LibraryGroupFilter>& filter,
                                            int64_t file, const CancellationToken& token = {}) const override;
    LibraryArtistPage artistPage(const LibraryGroupFilter& artist, const CancellationToken& token = {}) const override;
    LibraryTrackRowPage smartTracks(SmartList list, int64_t offset, int64_t limit, std::optional<uint64_t> revision,
                                    const CancellationToken& token = {}) const override;
    std::vector<PlayedMonth> playedMonths(const CancellationToken& token = {}) const override;
    LibraryTrackRowPage monthTracks(const std::string& monthStart, int64_t offset, int64_t limit,
                                    std::optional<uint64_t> revision, const CancellationToken& token = {}) const override;
    LibraryAlbumPage favoriteAlbums(int64_t offset, int64_t limit, std::optional<uint64_t> revision,
                                    const CancellationToken& token = {}) const override;
    LibraryGroupPage favoriteArtists(int64_t offset, int64_t limit, std::optional<uint64_t> revision,
                                     const CancellationToken& token = {}) const override;
    std::optional<ArtworkReference> artwork(const ArtworkRequest& request, const CancellationToken& token = {}) const override;
    ArtistPicture artistPicture(const std::string& name, bool lookUp, const CancellationToken& token = {}) override;
    ArtistPicture setArtistPicture(const std::string& name, const std::vector<uint8_t>& image) override;
    ArtistPicture removeArtistPicture(const std::string& name) override;
    ArtistPicture chooseArtistCandidate(const std::string& name, const std::string& mbid,
                                        const CancellationToken& token = {}) override;
    LibraryAlbumDetail albumDetail(int64_t album, const CancellationToken& token = {}) const override;
    std::vector<std::string> albumTrackPaths(const std::vector<int64_t>& albums,
                                             const CancellationToken& token = {}) const override;
    LibraryFolderListing browseFolder(std::optional<int64_t> folder, const CancellationToken& token = {}) const override;
    std::vector<LibraryTrackRow> folderTracks(int64_t folder, const CancellationToken& token = {}) const override;
    std::vector<LibraryTrackRow> folderTracksFrom(int64_t track, const CancellationToken& token = {}) const override;
    std::vector<int64_t> fileFolders(int64_t file) const override;
    std::vector<LibraryRootInfo> libraryRoots() const override;
    void setRootOneAtATime(int64_t root, bool oneAtATime) override;
    std::vector<LibraryAlbumInFolder> mergeCandidates(int64_t album, const CancellationToken& token = {}) const override;
    int64_t albumsMergedInto(int64_t album) const override;
    void mergeAlbums(int64_t main, const std::vector<int64_t>& others) override;
    void unmergeAlbum(int64_t album) override;
    void splitTracks(const std::vector<int64_t>& tracks, const std::string& title) override;
    void undoSplit(int64_t album) override;
    void setTrackDisc(const std::vector<int64_t>& tracks, std::optional<int64_t> disc) override;
    bool albumHasSplit(int64_t album) const override;
    FileCheckProgress fileCheckProgress() const override;
    std::vector<FileProblem> fileProblems() const override;
    void checkFiles(bool start) override;
    void setFileCheckMonthly(bool monthly) override;
    LibraryHealth libraryHealth(const CancellationToken& token = {}) const override;
    void hideDuplicates(int64_t keep, const std::vector<int64_t>& hide) override;
    void showDuplicates(const std::vector<int64_t>& tracks) override;
    LibraryRootContents libraryRootContents(int64_t root) const override;
    LibraryScanProgress libraryScanProgress() const override;
    LoudnessProgress loudnessProgress() const override;
    std::vector<PlaylistSummary> playlists() const override;
    PlaylistPage playlistItems(int64_t playlist, int64_t offset, int64_t limit) const override;
    SelectionPreview previewSelection(const std::vector<PlaylistSource>& sources,
                                      const CancellationToken& token = {}) const override;
    PlaylistChange createPlaylist(std::string name, const std::vector<PlaylistSource>& sources,
                                  const CancellationToken& token = {}) override;
    PlaylistChange addToPlaylist(int64_t playlist, std::optional<int64_t> revision, const std::vector<PlaylistSource>& sources,
                                 const CancellationToken& token = {}) override;
    PlaylistChange saveQueueAsPlaylist(std::string name, const std::string& zone = {}) override;
    PlaylistChange editPlaylist(const PlaylistEdit& edit) override;
    bool undoPlaylistChange(const PlaylistUndo& undo) override;
    PlaylistChange importPlaylist(const std::filesystem::path& file) override;
    void exportPlaylist(int64_t playlist, const std::filesystem::path& file) const override;
    std::string playlistText(int64_t playlist) const;
    void writeDiagnosticBundle(const std::filesystem::path& file, bool includePaths,
                               const std::string& appVersion) const override;
    DataRecovery dataRecovery() const override;
    std::vector<ServerFolder> serverFolders(const std::string& pathUtf8) const override;
    std::string keepFile(const std::filesystem::path& file) override;
    std::filesystem::path readableFile(const std::string& pathUtf8) const override;
    bool playerFirewallRule() const override;
    DiscordStatus discordStatus() const override;
    Lyrics lyrics(const std::string& pathUtf8) const override;
    FileDetails fileDetails(const std::string& pathUtf8) const override;
    std::optional<std::vector<uint8_t>> waveform(const std::string& pathUtf8) const override;
    LibraryScanStart scanLibraryNow(std::optional<int64_t> folder) override;
    void setDiscordTexts(const DiscordTexts& texts) override;
    ListenBrainzStatus listenBrainzStatus() const override;
    ListenBrainzStatus connectListenBrainz(const std::string& token) override;
    // Where to look for network players; before the first device scan.
    void setFinderOptions(const FinderOptions& options);
    void setAirPlayFinderOptions(const AirPlayFinderOptions& options);
    void setHQPlayerFinderOptions(const hqplayer::FinderOptions& options);
    // Tests: the local devices device scans find, in place of Windows'.
    void setLocalDevices(std::function<LocalDevices()> list);
    void defaultOutputChanged();
    // How background library work on `storage` goes while the zones play as they do now (docs/Plan.md §7.7).
    BackgroundPace backgroundPace(const std::filesystem::path& storage) const;
    // How the settings passed in were obtained (openSettings).
    void setSettingsRecovery(SettingsRecovery recovery);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace camel::server
