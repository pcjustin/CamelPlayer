// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// library.db on local storage with one writer thread (docs/Plan.md §7.6). Opening checks integrity and recovers from a
// damaged file; migrations are backed up first and a failed migration restores the previous database.
#pragma once
#include <condition_variable>
#include <atomic>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <mutex>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "Common/settings/Settings.h"
#include "Server/Library/LibrarySchema.h"
#include "Server/Library/Sqlite.h"
#include "Server/Artwork/ArtworkProvider.h"

// The separator of stored paths and the character after it: the paths of a folder's subtree sort between them.
#if defined(_WIN32)
#define CAMEL_LIBRARY_SEPARATOR "\\"
#define CAMEL_LIBRARY_PAST_SEPARATOR "]"
#else
#define CAMEL_LIBRARY_SEPARATOR "/"
#define CAMEL_LIBRARY_PAST_SEPARATOR "0"
#endif

namespace camel::server {

class MigrationError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
// The database has a schema a newer CamelPlayer made; it is left as it is.
class NewerLibraryError : public MigrationError {
public:
    using MigrationError::MigrationError;
};

// library.db could not be opened for a reason other than damage (another program holds it, the disk is full, a read
// failed); it was left as it is, and opening it again later may work.
class LibraryUnavailableError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// A listing asked for at a library state that has changed since: its rows would not be the ones asked for.
class LibraryRevisionChanged : public std::runtime_error {
public:
    LibraryRevisionChanged() : std::runtime_error("library query revision changed") {}
};

// The scans in progress (none when idle), summed over roots: files their listings found so far, files they checked,
// and how many have checked everything and are finishing (regrouping albums).
struct LibraryScanProgress {
    int64_t scans = 0;
    int64_t found = 0, checked = 0;
    int64_t finishing = 0;
};

// Loudness analysis for ReplayGain: tracks with a value from their tags or analysis, of the tracks it covers.
struct LoudnessProgress {
    int64_t analyzed = 0, total = 0;
    bool running = false; // an album is being analyzed now
};

// What playback reads now, for background work to give way to (docs/Plan.md §7.7).
struct PlaybackReads {
    std::vector<std::filesystem::path> files; // the playing file and the prepared next one; none while nothing plays
    bool ahead = false;                       // the engine holds enough decoded audio for other reads of their storage
};
// How background work on `storage` goes while playback reads as `reads`: at full speed, with one worker, or waiting
// until the engine is ahead again.
enum class BackgroundPace : uint8_t { Full, One, Wait };
BackgroundPace backgroundPace(const PlaybackReads& reads, const std::filesystem::path& storage);

// The kinds of background library work, each with its own number of workers at High.
enum class BackgroundWork : uint8_t { Scan, Fingerprints, Covers, Loudness, Waveforms };

class LibraryStore {
public:
    struct OpenReport {
        bool created = false;        // no database existed
        bool checked = false;        // the previous run did not close it, so its pages were checked
        bool damaged = false;        // the existing file failed its check and was kept as library.db.bad
        bool restoredBackup = false; // ... and the newest backup replaced it
        std::optional<int> migratedFrom;
    };

    // Opens or creates `directory`/library.db, which must be on a local disk. Throws MigrationError (after restoring the
    // database as it was) when a migration fails, NewerLibraryError when the schema is newer than `migrations`, and
    // LibraryUnavailableError when it cannot be opened though it is not damaged.
    explicit LibraryStore(const std::filesystem::path& directory, const std::vector<Migration>& migrations = libraryMigrations());
    ~LibraryStore();
    LibraryStore(const LibraryStore&) = delete;
    LibraryStore& operator=(const LibraryStore&) = delete;

    // Finishes the queued writes and closes the database as a clean exit; later writes throw, reads still open.
    void close();

    const OpenReport& report() const { return report_; }
    const std::filesystem::path& path() const { return path_; }

    // Runs `work` on the writer thread inside one transaction; the future rethrows its exception (the transaction is
    // then rolled back).
    std::future<void> write(std::function<void(sqlite::Database&)> work);
    // Queues rewriting the file without the pages deleted rows freed (VACUUM), so it shrinks, and empties the WAL.
    std::future<void> compact();
    // A read-only connection for the calling thread; WAL lets it read while the writer writes.
    sqlite::Database openReader() const;
    LibraryScanProgress scanProgress() const {
        return {scanning_.load(), scanFound_.load(), scanChecked_.load(), scanFinishing_.load()};
    }
    // Counts the committed writes to files and roots, so background work over files can wait for them to change rather
    // than for any commit, such as the queue session saved every few seconds while playing.
    uint64_t fileChanges() const { return fileChanges_.load(); }
    // The same for the tracks table.
    uint64_t trackChanges() const { return trackChanges_.load(); }
    // The same for the albums and covers tables.
    uint64_t albumChanges() const { return albumChanges_.load(); }

    // library.db.daily-YYYYMMDD.bak: a copy taken while idle, or at exit, once the last is a day old; kept only when it
    // passes quick_check. A damaged database is replaced by it before the migration backups. True when one was made.
    bool backupIfDue();

    // How many workers background work of `kind` takes while playback leaves it the storage, of the `high` it takes at
    // High: one at Low, half at Medium (at least one), all at High (docs/Task-breakdown.md SC-R01). While a scan the
    // user started runs, and until each kind of work has caught up with what it found, every kind takes all.
    unsigned backgroundWorkers(BackgroundWork kind, unsigned high) const;
    void setScanSpeed(ScanSpeed speed) { scanSpeed_ = speed; }
    void userScanStarted();
    void userScanEnded();
    // The work of `kind` has nothing left to do; after a scan the user started, it goes back to the scan speed.
    void caughtUp(BackgroundWork kind);

    static constexpr int kKeptBackups = 3;
    static constexpr int kKeptDailyBackups = 1;

private:
    friend class LibraryScanner;
    std::atomic<unsigned> activeScans_{0};
    std::atomic<int64_t> scanning_{0}, scanFound_{0}, scanChecked_{0}, scanFinishing_{0};
    std::atomic<uint64_t> fileChanges_{0}, trackChanges_{0}, albumChanges_{0};
    std::atomic<ScanSpeed> scanSpeed_{ScanSpeed::Low};
    std::atomic<int> userScans_{0};
    std::atomic<uint8_t> followingUserScan_{0}; // a bit per BackgroundWork still at High after a user's scan
    struct RowsWritten {
        bool files = false; // files or roots
        bool tracks = false;
        bool albums = false; // albums or covers
    } rowsWritten_;          // by the transaction on the writer thread
    // Different roots scan at the same time; scanMutex_ serializes what crosses roots (finishing a scan,
    // absorbing roots), and each root's lock (under jobsMutex_) keeps one scan per root.
    std::mutex scanMutex_;
    std::map<int64_t, std::unique_ptr<std::mutex>> rootLocks_;
    std::mutex jobsMutex_;
    std::multimap<int64_t, CancellationToken> jobs_;
    void writerMain();
    std::future<void> enqueue(std::packaged_task<void()> task);

    std::filesystem::path path_;
    OpenReport report_;
    std::optional<sqlite::Database> db_;
    // Readers given back, about as many as read at once with ten Control points and the background work.
    std::shared_ptr<sqlite::ConnectionPool> readers_ = std::make_shared<sqlite::ConnectionPool>(16);
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::packaged_task<void()>> queue_;
    bool quit_ = false;
    std::thread writer_;
};

// A path on a network share or mapped network drive.
bool isNetworkPath(const std::filesystem::path& path);

} // namespace camel::server
