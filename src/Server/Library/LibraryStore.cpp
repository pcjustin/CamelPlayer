// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Library/LibraryStore.h"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <utility>

#include <nlohmann/json.hpp>

#include "Common/platform/LocalTime.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Storage.h"
#include "Common/util/Log.h"
#include "Server/Library/LibraryIdentity.h"
#include "Server/Library/LibraryText.h"

namespace camel::server {
namespace {

std::filesystem::path withSuffix(const std::filesystem::path& p, const wchar_t* suffix) {
    return std::filesystem::path(p).concat(suffix);
}

// The database file and its WAL companions.
void removeDatabase(const std::filesystem::path& db) {
    std::error_code ec;
    for (const wchar_t* suffix : {L"", L"-wal", L"-shm"}) std::filesystem::remove(withSuffix(db, suffix), ec);
}

bool healthy(sqlite::Database& db) {
    auto check = db.prepare("PRAGMA quick_check");
    return check.step() && check.text(0) == "ok";
}

// Only damage is repaired. A database another program holds, a full disk or a failing read says nothing about the
// file, which is left as it is and reported.
void unlessDamaged(const std::filesystem::path& path, const sqlite::Error& e) {
    const int primary = e.code() & 0xff;
    if (primary != SQLITE_CORRUPT && primary != SQLITE_NOTADB)
        throw LibraryUnavailableError("library.db cannot be opened, and was left as it is: " + std::string(e.what()) + " (" +
                                      std::to_string(e.code()) + ")");
    log::warn("library: %s is damaged: %s", utf8Of(path).c_str(), e.what());
}

enum class PageCheck : uint8_t { HeaderOnly, EveryPage };

constexpr auto kSharedMemoryFilePatience = std::chrono::seconds(5);
constexpr auto kSharedMemoryFileRetry = std::chrono::milliseconds(50);

bool sharedMemoryFileIsMappedElsewhere(const sqlite::Error& e) {
    return e.code() == SQLITE_IOERR_TRUNCATE;
}

std::optional<sqlite::Database> openUnlessDamaged(const std::filesystem::path& path, PageCheck check) {
    const auto giveUp = std::chrono::steady_clock::now() + kSharedMemoryFilePatience;
    for (bool waited = false;; waited = true) {
        try {
            sqlite::Database db(path);
            if (check == PageCheck::EveryPage && !healthy(db)) return std::nullopt;
            db.userVersion();
            return db;
        } catch (const sqlite::Error& e) {
            if (!sharedMemoryFileIsMappedElsewhere(e) || std::chrono::steady_clock::now() >= giveUp) {
                unlessDamaged(path, e);
                return std::nullopt;
            }
            if (!waited) log::warn("library: another program still has library.db-shm mapped; opening again until it lets go");
        }
        std::this_thread::sleep_for(kSharedMemoryFileRetry);
    }
}

// library.db.v<N>.bak files, newest schema first.
std::vector<std::pair<int, std::filesystem::path>> backups(const std::filesystem::path& db) {
    std::vector<std::pair<int, std::filesystem::path>> out;
    std::error_code ec;
    const std::string prefix = utf8Of(db.filename()) + ".v";
    for (const auto& entry : std::filesystem::directory_iterator(db.parent_path(), ec)) {
        const std::string name = utf8Of(entry.path().filename());
        if (name.size() <= prefix.size() + 4 || !name.starts_with(prefix) || !name.ends_with(".bak")) continue;
        const std::string number = name.substr(prefix.size(), name.size() - prefix.size() - 4);
        if (number.empty() || number.find_first_not_of("0123456789") != std::string::npos) continue;
        out.emplace_back(std::stoi(number), entry.path());
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    return out;
}

std::filesystem::path dailyBackupName(const std::filesystem::path& db) {
    const auto now = platform::localTime();
    wchar_t suffix[32];
    swprintf(suffix, std::size(suffix), L".daily-%04u%02u%02u.bak", now.year, now.month, now.day);
    return withSuffix(db, suffix);
}

// library.db.daily-YYYYMMDD.bak files, newest first; those dated after today, made while the clock was ahead, last.
std::vector<std::filesystem::path> dailyBackups(const std::filesystem::path& db) {
    std::vector<std::filesystem::path> out;
    std::error_code ec;
    const std::string prefix = utf8Of(db.filename()) + ".daily-";
    for (const auto& entry : std::filesystem::directory_iterator(db.parent_path(), ec)) {
        const std::string name = utf8Of(entry.path().filename());
        if (name.size() != prefix.size() + 12 || !name.starts_with(prefix) || !name.ends_with(".bak")) continue;
        if (name.substr(prefix.size(), 8).find_first_not_of("0123456789") != std::string::npos) continue;
        out.push_back(entry.path());
    }
    const auto today = dailyBackupName(db).filename();
    std::sort(out.begin(), out.end(), [&](const auto& a, const auto& b) {
        const bool aheadA = a.filename() > today, aheadB = b.filename() > today;
        return aheadA != aheadB ? aheadB : a > b;
    });
    return out;
}

// cjk_grams(names...): the Han, kana and Hangul characters and character pairs of a track's names, as a JSON array, which
// track_pairs' triggers keep for each track.
void cjkGramsOf(sqlite3_context* context, int count, sqlite3_value** values) {
    std::vector<std::string> grams;
    for (int i = 0; i < count; ++i)
        if (const auto* text = sqlite3_value_text(values[i]))
            for (auto& gram : cjkGrams(reinterpret_cast<const char*>(text))) grams.push_back(std::move(gram));
    std::ranges::sort(grams);
    grams.erase(std::ranges::unique(grams).begin(), grams.end());
    const auto json = nlohmann::json(grams).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    sqlite3_result_text64(context, json.data(), json.size(), SQLITE_TRANSIENT, SQLITE_UTF8);
}

void configure(sqlite::Database& db) {
    // Scan batches touch FTS and index pages across the whole database; the default 2 MiB cache rereads them per row.
    // The WAL never shrinks by itself, and reading a large one is what makes opening the library slow.
    db.exec("PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL; PRAGMA foreign_keys = ON; PRAGMA cache_size = -65536; "
            "PRAGMA journal_size_limit = 67108864;");
    if (sqlite3_create_function_v2(db.handle(), "cjk_grams", -1, SQLITE_UTF8 | SQLITE_DETERMINISTIC | SQLITE_INNOCUOUS, nullptr,
                                   cjkGramsOf, nullptr, nullptr, nullptr) != SQLITE_OK)
        throw sqlite::Error(sqlite3_errcode(db.handle()), "library.db: cannot add cjk_grams");
}

} // namespace

BackgroundPace backgroundPace(const PlaybackReads& reads, const std::filesystem::path& storage) {
    if (reads.files.empty()) return BackgroundPace::Full;
    const auto key = library::storageKey(storage);
    for (const auto& file : reads.files)
        if (const auto playing = library::storageKey(file); key.empty() || playing.empty() || key == playing)
            return reads.ahead ? BackgroundPace::One : BackgroundPace::Wait;
    return BackgroundPace::One;
}

namespace {

uint8_t bitOf(BackgroundWork kind) {
    return uint8_t(1u << unsigned(kind));
}

} // namespace

unsigned LibraryStore::backgroundWorkers(BackgroundWork kind, unsigned high) const {
    high = std::max(1u, high);
    if (userScans_.load() > 0 || (followingUserScan_.load() & bitOf(kind)) != 0) return high;
    switch (scanSpeed_.load()) {
    case ScanSpeed::Low:
        return 1;
    case ScanSpeed::Medium:
        return std::max(1u, high / 2);
    case ScanSpeed::High:
        break;
    }
    return high;
}

void LibraryStore::userScanStarted() {
    ++userScans_;
}

void LibraryStore::userScanEnded() {
    if (--userScans_ == 0)
        followingUserScan_ = uint8_t(bitOf(BackgroundWork::Fingerprints) | bitOf(BackgroundWork::Covers) |
                                     bitOf(BackgroundWork::Loudness) | bitOf(BackgroundWork::Waveforms));
}

void LibraryStore::caughtUp(BackgroundWork kind) {
    if (userScans_.load() == 0) followingUserScan_ &= uint8_t(~bitOf(kind));
}

bool isNetworkPath(const std::filesystem::path& path) {
    return platform::isOnNetwork(path);
}

LibraryStore::LibraryStore(const std::filesystem::path& directory, const std::vector<Migration>& migrations)
    : path_(directory / L"library.db") {
    if (isNetworkPath(directory)) throw std::runtime_error("library.db must be on a local disk, not " + utf8Of(directory));
    std::filesystem::create_directories(directory);

    std::error_code ec;
    // Present while a store has the database open, so finding it means the previous run crashed or was ended.
    const auto marker = withSuffix(path_, L".open");
    report_.checked = std::filesystem::exists(path_, ec) && std::filesystem::exists(marker, ec);
    if (!std::filesystem::exists(path_, ec)) {
        report_.created = true;
        db_.emplace(path_);
    } else if (auto db = openUnlessDamaged(path_, report_.checked ? PageCheck::EveryPage : PageCheck::HeaderOnly)) {
        db_.emplace(std::move(*db));
    } else {
        report_.damaged = true;
        const auto bad = withSuffix(path_, L".bad");
        removeDatabase(bad);
        std::filesystem::rename(path_, bad, ec);
        removeDatabase(path_);
        auto candidates = dailyBackups(path_);
        for (const auto& [version, backup] : backups(path_)) candidates.push_back(backup);
        for (const auto& backup : candidates) {
            std::filesystem::copy_file(backup, path_, std::filesystem::copy_options::overwrite_existing, ec);
            auto restored = ec ? std::nullopt : openUnlessDamaged(path_, PageCheck::EveryPage);
            if (restored) {
                db_.emplace(std::move(*restored));
                report_.restoredBackup = true;
                log::warn("library: damaged database replaced by %s", utf8Of(backup.filename()).c_str());
                break;
            }
            removeDatabase(path_);
        }
        if (!db_) {
            log::warn("library: damaged database replaced by an empty one; the library is rebuilt by scanning");
            db_.emplace(path_);
        }
    }
    configure(*db_);
    db_->exec("PRAGMA wal_checkpoint(TRUNCATE)"); // what a crash left
    std::ofstream{marker}.close();

    const int version = db_->userVersion();
    if (std::cmp_greater(version, migrations.size()))
        throw NewerLibraryError("library.db has schema version " + std::to_string(version) + ", newer than this program (" +
                                std::to_string(migrations.size()) + ")");
    if (std::cmp_less(version, migrations.size())) {
        std::optional<std::filesystem::path> backup;
        if (version > 0) {
            backup = withSuffix(path_, (L".v" + std::to_wstring(version) + L".bak").c_str());
            db_->backupTo(*backup);
            const auto all = backups(path_);
            for (size_t i = kKeptBackups; i < all.size(); i++) std::filesystem::remove(all[i].second, ec);
        }
        try {
            migrate(*db_, migrations);
            report_.migratedFrom = version;
        } catch (const std::exception& e) {
            db_.reset();
            removeDatabase(path_);
            if (backup) std::filesystem::copy_file(*backup, path_, std::filesystem::copy_options::overwrite_existing);
            throw MigrationError("library.db migration from schema " + std::to_string(version) + " failed (" + e.what() +
                                 "); the previous database was kept");
        }
    }
    sqlite3_update_hook(
        db_->handle(),
        [](void* changes, int, const char*, const char* table, sqlite3_int64) {
            auto& written = *static_cast<RowsWritten*>(changes);
            if (std::strcmp(table, "files") == 0 || std::strcmp(table, "roots") == 0) written.files = true;
            if (std::strcmp(table, "tracks") == 0) written.tracks = true;
            if (std::strcmp(table, "albums") == 0 || std::strcmp(table, "covers") == 0) written.albums = true;
        },
        &rowsWritten_);
    writer_ = std::thread([this] { writerMain(); });
}

LibraryStore::~LibraryStore() {
    close();
}

void LibraryStore::close() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    cv_.notify_all();
    if (writer_.joinable()) writer_.join();
    readers_->close();
    if (db_) {
        // A reader that outlives this connection cannot remove the WAL, so it is emptied here. A busy one leaves it for
        // the next open, without holding up the exit.
        try {
            db_->exec("PRAGMA busy_timeout = 200; PRAGMA wal_checkpoint(TRUNCATE)");
        } catch (const sqlite::Error& e) {
            log::warn("library: cannot empty the WAL: %s", e.what());
        }
    }
    db_.reset();
    std::error_code ec;
    std::filesystem::remove(withSuffix(path_, L".open"), ec);
}

std::future<void> LibraryStore::write(std::function<void(sqlite::Database&)> work) {
    return enqueue(std::packaged_task<void()>([this, work = std::move(work)] {
        sqlite::Transaction t(*db_);
        rowsWritten_ = {};
        work(*db_);
        t.commit();
        // Only once committed, so a reader that sees the new count also sees the rows.
        if (rowsWritten_.files) fileChanges_.fetch_add(1);
        if (rowsWritten_.tracks) trackChanges_.fetch_add(1);
        if (rowsWritten_.albums) albumChanges_.fetch_add(1);
    }));
}

std::future<void> LibraryStore::compact() {
    return enqueue(std::packaged_task<void()>([this] {
        std::error_code ec;
        const auto before = std::filesystem::file_size(path_, ec);
        db_->exec("VACUUM");
        db_->exec("PRAGMA wal_checkpoint(TRUNCATE)");
        log::info("library: compacted from %llu to %llu MB", before >> 20, std::filesystem::file_size(path_, ec) >> 20);
    }));
}

std::future<void> LibraryStore::enqueue(std::packaged_task<void()> task) {
    auto done = task.get_future();
    {
        std::lock_guard lock(mutex_);
        if (quit_) throw std::runtime_error("library.db is closed");
        queue_.push_back(std::move(task));
    }
    cv_.notify_all();
    return done;
}

bool LibraryStore::backupIfDue() {
    std::error_code ec;
    if (const auto daily = dailyBackups(path_); !daily.empty()) {
        const auto made = std::filesystem::last_write_time(daily.front(), ec);
        const auto age = std::filesystem::file_time_type::clock::now() - made;
        if (!ec && age >= age.zero() && age < std::chrono::hours(24)) return false;
    }
    const auto target = dailyBackupName(path_);
    const auto temp = withSuffix(target, L".tmp");
    removeDatabase(temp);
    try {
        openReader().backupTo(temp);
        bool usable = false;
        {
            sqlite::Database copy(temp);
            usable = healthy(copy);
        }
        if (!usable) {
            removeDatabase(temp);
            log::warn("library: the daily backup failed its check and was dropped");
            return false;
        }
        std::filesystem::rename(temp, target);
    } catch (const std::exception& e) {
        removeDatabase(temp);
        log::warn("library: daily backup failed: %s", e.what());
        return false;
    }
    const auto all = dailyBackups(path_);
    for (size_t i = kKeptDailyBackups; i < all.size(); i++) std::filesystem::remove(all[i], ec);
    log::info("library: daily backup %s", utf8Of(target.filename()).c_str());
    return true;
}

sqlite::Database LibraryStore::openReader() const {
    if (sqlite3* kept = readers_->take()) return {kept, readers_};
    sqlite::Database reader(path_, sqlite::Database::Mode::ReadOnly);
    // A broad search reads about 2,000 tracks spread over the whole file, which SQLite's default 2 MiB cache read again
    // on every search. Not mapped: a reader kept idle would hold the file mapped, which Windows cannot then shrink.
    reader.exec("PRAGMA query_only = ON; PRAGMA cache_size = -16384");
    reader.keepIn(readers_);
    return reader;
}

void LibraryStore::writerMain() {
    for (;;) {
        std::packaged_task<void()> task;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&] { return quit_ || !queue_.empty(); });
            if (queue_.empty()) return; // quitting with nothing left to write
            task = std::move(queue_.front());
            queue_.pop_front();
        }
        task();
    }
}

} // namespace camel::server
