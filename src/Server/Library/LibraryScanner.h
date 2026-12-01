// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#include <chrono>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "Common/AudioFormat.h"
#include "Common/AudioTypes.h"
#include "Server/Artwork/ArtworkProvider.h"
#include "Server/Library/LibraryStore.h"

namespace TagLib {
class PropertyMap;
}

namespace camel::server {

// A file's stream as the library reads it, for the scan and the file details alike: its format, what its decoder
// tells (DSD at its 1-bit rate) and whether the length is an estimate. A FLAC file's scan reads its STREAMINFO instead.
struct LibraryStream {
    audio::AudioFormat format{};
    audio::SourceInfo info;
    bool lengthEstimated = false;
};
LibraryStream readLibraryStream(const std::filesystem::path& path);
// A ReplayGain tag's value as the library reads it.
std::optional<double> libraryGain(const TagLib::PropertyMap& tags, const char* name);

std::filesystem::path canonicalLibraryPath(const std::filesystem::path& path);
// The library's key for `path` from its spelling alone: canonicalLibraryPath's result for a path the library gave out,
// without opening the file, which costs a network round trip per file on a share.
std::filesystem::path spelledLibraryPath(const std::filesystem::path& path);

struct ScanReport {
    bool complete = false;
    // Folders left for the monitor to scan again: fingerprints put off while music played, a folder not checked.
    std::vector<std::filesystem::path> deferred;
    bool online = true;
    uint32_t rootError = 0; // Win32 error distinguishes access denial from a missing/offline root
    size_t seen = 0, updated = 0, moved = 0;
    size_t edited = 0;               // files already listed whose size or time changed
    size_t deleted = 0;              // files missing for 30 days, deleted with what hangs on them
    size_t linksPassedOver = 0;      // links (library::isLink), files and folders alike, which the scan does not follow
    size_t onlineOnlyPassedOver = 0; // cloud files and folders whose data is not here (library::onlineOnly), not read
    std::vector<std::string> diagnostics;
};

struct FingerprintReport {
    bool complete = false;
    size_t hashed = 0;
    std::vector<std::string> diagnostics;
};

// Internal Server service; LibraryStore must outlive it. Public browse/command DTOs arrive in M3-R07.
class LibraryScanner {
public:
    // The callbacks must be thread-safe; monitor scan workers and fingerprinting may call them concurrently.
    // `coversShown`: the window reads covers, so work waits; `playback`: what playback reads now.
    explicit LibraryScanner(LibraryStore& store, std::function<bool()> coversShown = {},
                            std::function<PlaybackReads()> playback = {})
        : store_(store), coversShown_(std::move(coversShown)), playback_(std::move(playback)) {}
    int64_t addRoot(const std::filesystem::path& path);
    // Takes the folder out of the library at once, then queues deleting it (see deleteRemovedRoots); the future is ready
    // once the database is compacted.
    std::future<void> removeRoot(int64_t root);
    // Reads the folder one file at a time or not, kept in the library; until set, as the system says of its drive.
    void setOneAtATime(int64_t root, bool oneAtATime);
    // Applies what each folder was set to, at the start.
    void applyOneAtATime();
    // Merges `others` into `main`, which keeps its title, album artist, cover and year, the others' discs following its
    // own; kept in the library by each album's folder, title and album artist, so a rescan or rebuild merges them again,
    // and never written to the files (OP-R137). An album merged before stays merged into `main`.
    void mergeAlbums(int64_t main, const std::vector<int64_t>& others);
    // Takes apart the albums merged into `album`.
    void unmergeAlbum(int64_t album);
    // Moves `tracks` to an album of their own named `title`, in their folder; kept in the library by each file's path, so
    // a rescan or rebuild splits them again, and never written to the files (OP-R138).
    void splitTracks(const std::vector<int64_t>& tracks, const std::string& title);
    // Brings back the tracks split from `album`, or the tracks of `album` that were split from another.
    void undoSplit(int64_t album);
    // Gives `tracks` disc `disc` in place of what their tags or folders give, or goes back to that without one.
    void setTrackDisc(const std::vector<int64_t>& tracks, std::optional<int64_t> disc);
    // Queues deleting every removed folder with its files and everything that hangs only on them, and compacting
    // library.db afterwards. Favorite artists and composers and artist pictures, kept by name, stay.
    std::future<void> deleteRemovedRoots();
    // Queues replacing a track's length with the exact one playback measured, where the scan estimated it or a header
    // declared another; a row that already holds it is not written.
    void recordExactLength(int64_t file, uint32_t sampleRate, uint64_t frames);
    // With `folders` (inside the root), only those subtrees are listed and reconciled: what a change notification named.
    // A folder that no longer exists just loses its files; one that cannot be checked leaves them, and the scan incomplete
    // and deferred. The root's last complete scan time is left as it was.
    ScanReport scan(int64_t root, const CancellationToken& token = {}, const std::vector<std::filesystem::path>& folders = {});
    // Records sampled fingerprints of present files that have none or only a full one.
    FingerprintReport fingerprint(int64_t root, const CancellationToken& token = {});

private:
    friend class LibraryMonitor;
    LibraryStore& store_;
    std::function<bool()> coversShown_;
    std::function<PlaybackReads()> playback_;
    std::function<BackgroundPace()> pace(const std::filesystem::path& root) const;
    std::mutex& rootLock(int64_t root);
};

// Settings › Rebuild library: the next complete scan of every root rereads each file's tags and covers,
// keeping file identities (so play statistics and playlists stay) and stored fingerprints.
void requestMetadataReread(LibraryStore& store);
// How many times files left the library (removed folders, files missing for 30 days), for those holding file ids.
int64_t libraryDeletions(sqlite::Database& db);

class LibraryMonitor {
public:
    struct Options {
        std::chrono::milliseconds pollInterval{std::chrono::minutes(30)};     // local roots; zero disables polling
        std::chrono::milliseconds networkPollInterval{std::chrono::hours(6)}; // shares; zero disables polling
        // A storage whose scan found an edit that no change notification named, as a NAS sends none for a write that keeps a
        // file's size; kept in the library, so after a restart too.
        std::chrono::milliseconds missedEditsPollInterval{std::chrono::minutes(30)};
        std::chrono::milliseconds offlineInterval{std::chrono::seconds(60)};
        std::chrono::milliseconds coalesce{std::chrono::seconds(2)};
        // Changes that go on, as a long copy makes, start their scan at the latest this long after the first of them.
        std::chrono::milliseconds latestStart{std::chrono::seconds(30)};
        std::function<bool()> coversShown;
        std::function<PlaybackReads()> playback;
        bool watchChanges = true; // off in tests, standing for a share whose change notifications are missed
        // On in tests, standing for storage that refuses change notifications (some NAS and SMB servers, rclone, WebDAV).
        bool refuseNotifications = false;
        // On in tests, standing for such a NAS: notifications of a file's contents or times changing are dropped.
        bool ignoreModified = false;
        // Whether a root can be listed; set in tests, standing for a share that does not answer.
        std::function<bool(const std::filesystem::path&)> reachable;
    };
    explicit LibraryMonitor(LibraryStore& store);
    LibraryMonitor(LibraryStore& store, const Options& options);
    ~LibraryMonitor();
    LibraryMonitor(const LibraryMonitor&) = delete;
    LibraryMonitor& operator=(const LibraryMonitor&) = delete;
    // Rereads the registered roots on the next pass instead of after the availability interval.
    void refreshRoots();
    // Scans every online root now, at High as the user asked for it.
    void rescanAll();
    // Scans a root just added, at the scan speed, as the scan at the start does.
    void scanAdded(int64_t root);
    // Scan now and Scan this folder: every online root, or `folder` of `root` and everything below it, finding only what
    // changed, at High as the user asked for it; a root whose scan runs already is left to it.
    void scanAll();
    void scanFolder(int64_t root, const std::filesystem::path& folder);
    // Stops scanning without waiting, which the destructor does.
    void cancel();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace camel::server
