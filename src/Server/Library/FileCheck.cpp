// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Library/FileCheck.h"

#include <algorithm>
#include <chrono>
#include <set>
#include <utility>

#include "Common/util/Log.h"
#include "Common/util/Text.h"
#include "Engine/decode/FormatProbe.h"
#include "Engine/decode/IDecoder.h"
#include "Server/Library/DiskTurns.h"
#include "Server/Library/LibraryViews.h"

namespace camel::server {
namespace {

constexpr int64_t kMonth = int64_t{30} * 24 * 60 * 60;
constexpr const char* kRunKey = "file_check_run";         // when the check under way started; absent for none
constexpr const char* kAutoKey = "file_check_auto";       // the check under way is the monthly one
constexpr const char* kMonthlyKey = "file_check_monthly"; // checked again once a month
constexpr const char* kCompletedKey = "file_check_completed";
constexpr const char* kStoppedKey = "file_check_stopped";
// The library's audio files whose storage can be read now.
constexpr const char* kAudioFiles = " FROM tracks t JOIN files f ON f.id=t.file_id WHERE f.available=1 AND "
                                    "EXISTS(SELECT 1 FROM roots r WHERE r.id=f.root_id AND r.online=1 AND r.removed IS NULL)";

int64_t stateOf(sqlite::Database& db, const char* key) {
    auto row = db.prepare("SELECT value FROM app_state WHERE key=?");
    return row.bind(1, std::string(key)).step() ? row.integer(0) : 0;
}

void setState(sqlite::Database& db, const char* key, std::optional<int64_t> value) {
    if (value)
        db.prepare("INSERT OR REPLACE INTO app_state(key,value) VALUES(?,?)").bind(1, std::string(key)).bind(2, *value).run();
    else
        db.prepare("DELETE FROM app_state WHERE key=?").bind(1, std::string(key)).run();
}

int64_t systemNow() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

FileChecker::Options withClock(FileChecker::Options options) {
    if (!options.now) options.now = systemNow;
    return options;
}

} // namespace

FileVerdict checkFile(const std::filesystem::path& file, const DecoderByFormat& decoders,
                      const std::function<bool()>& cancelled) {
    FileVerdict verdict;
    std::unique_ptr<audio::IDecoder> decoder;
    try {
        const auto format = audio::probeFormat(file);
        decoder = audio::openDecoder(decoderFor(decoders, format), file, format);
    } catch (const audio::Error& e) {
        // A format CamelPlayer does not play, as a 32-bit file, is no damage.
        if (e.code() != audio::ErrorCode::UnsupportedStream) verdict.kind = FileProblemKind::Unreadable;
        verdict.detail = e.what();
        return verdict;
    } catch (const std::exception& e) {
        verdict.kind = FileProblemKind::Unreadable;
        verdict.detail = e.what();
        return verdict;
    }
    const auto& info = decoder->info();
    constexpr size_t kFrames = 16384;
    std::vector<int32_t> samples(kFrames * std::max(1u, info.channels));
    uint64_t decoded = 0;
    for (;;) {
        if (cancelled && cancelled()) {
            verdict.cancelled = true;
            return verdict;
        }
        size_t got = 0;
        try {
            got = decoder->read(samples.data(), kFrames);
        } catch (const std::exception& e) {
            verdict.detail = e.what();
            verdict.kind = verdict.detail == audio::kFlacMd5Mismatch ? FileProblemKind::ChecksumMismatch
                           : verdict.detail == audio::kFlacCutShort  ? FileProblemKind::CutShort
                                                                     : FileProblemKind::Damaged;
            return verdict;
        }
        if (!got) break;
        decoded += got;
    }
    if (info.totalFrames && decoded < info.totalFrames) {
        verdict.kind = FileProblemKind::CutShort;
        verdict.detail = std::to_string(decoded) + " of " + std::to_string(info.totalFrames) + " frames";
    }
    return verdict;
}

std::vector<FileProblem> fileProblems(const LibraryStore& store) {
    std::vector<FileProblem> problems;
    auto db = store.openReader();
    auto rows = db.prepare("SELECT c.file_id,c.problem,coalesce(c.detail,''),c.checked_at FROM file_checks c "
                           "JOIN files f ON f.id=c.file_id WHERE c.problem IS NOT NULL AND f.available=1 ORDER BY f.path");
    while (rows.step()) {
        FileProblem problem;
        problem.file = rows.integer(0);
        problem.kind = FileProblemKind(rows.integer(1));
        problem.detail = rows.text(2);
        problem.checkedAt = rows.integer(3);
        problems.push_back(std::move(problem));
    }
    rows.reset();
    for (auto& problem : problems) problem.path = libraryStoredPath(db, problem.file).value_or(std::string());
    return problems;
}

FileChecker::FileChecker(LibraryStore& store, Options options)
    : store_(store), options_(withClock(std::move(options))), thread_([this](const std::stop_token& stop) { run(stop); }) {}

FileChecker::~FileChecker() {
    thread_.request_stop();
    if (thread_.joinable()) thread_.join();
}

void FileChecker::check(bool start) {
    store_
        .write([&](sqlite::Database& db) {
            if (!start) {
                if (stateOf(db, kRunKey)) setState(db, kStoppedKey, options_.now());
                setState(db, kRunKey, std::nullopt);
                setState(db, kAutoKey, std::nullopt);
                return;
            }
            // A run is told apart by when it started, so one started within the second of the last starts afresh too.
            setState(db, kRunKey, std::max(options_.now(), stateOf(db, kRunKey) + 1));
            setState(db, kAutoKey, std::nullopt);
        })
        .get();
}

void FileChecker::setMonthly(bool monthly) {
    store_.write([&](sqlite::Database& db) { setState(db, kMonthlyKey, monthly ? std::optional<int64_t>(1) : std::nullopt); })
        .get();
}

FileCheckProgress FileChecker::progress() const {
    FileCheckProgress progress;
    auto db = store_.openReader();
    const auto run = stateOf(db, kRunKey);
    progress.running = run != 0;
    progress.monthly = stateOf(db, kMonthlyKey) != 0;
    progress.completed = stateOf(db, kCompletedKey);
    progress.total = db.scalar(std::string("SELECT COUNT(*)") + kAudioFiles).value_or(0);
    if (auto checked = db.prepare("SELECT COUNT(*) FROM file_checks WHERE run=?"); run && checked.bind(1, run).step())
        progress.checked = checked.integer(0);
    progress.problems = db.scalar("SELECT COUNT(*) FROM file_checks c JOIN files f ON f.id=c.file_id "
                                  "WHERE c.problem IS NOT NULL AND f.available=1")
                            .value_or(0);
    return progress;
}

void FileChecker::run(const std::stop_token& stop) {
    using namespace std::chrono_literals;
    bool rest = true;
    while (!stop.stop_requested()) {
        if (rest)
            for (int i = 0; i < 10 && !stop.stop_requested(); ++i) std::this_thread::sleep_for(100ms);
        rest = true;
        try {
            if (store_.scanProgress().scans > 0) continue;
            int64_t started = 0;
            bool monthly = false;
            {
                auto db = store_.openReader();
                started = stateOf(db, kRunKey);
                monthly = stateOf(db, kAutoKey) != 0;
                const auto last = std::max(stateOf(db, kCompletedKey), stateOf(db, kStoppedKey));
                const bool due = stateOf(db, kMonthlyKey) != 0 && options_.now() - last >= kMonth;
                if (!started && due && options_.playback().files.empty()) {
                    store_
                        .write([&](sqlite::Database& w) {
                            setState(w, kRunKey, options_.now());
                            setState(w, kAutoKey, 1);
                        })
                        .get();
                    log::info("file check: the monthly check starts");
                    rest = false;
                    continue;
                }
            }
            if (!started) continue;
            // The monthly check reads only while nothing plays; one asked for gives way as other background work does.
            if (monthly && !options_.playback().files.empty()) continue;
            rest = !checkSome(stop, started, monthly);
        } catch (const std::exception& e) {
            log::warn("file check: %s", e.what());
        }
    }
}

// The next files of the check that started at `started`; false when it waited, or when every file is checked and the
// check has ended.
bool FileChecker::checkSome(const std::stop_token& stop, int64_t started, bool monthly) {
    struct File {
        int64_t id = 0;
        std::filesystem::path path;
    };
    std::vector<File> files;
    {
        auto db = store_.openReader();
        auto rows = db.prepare(std::string("SELECT f.id,f.path") + kAudioFiles +
                               " AND NOT EXISTS(SELECT 1 FROM file_checks c WHERE c.file_id=f.id AND c.run=?) "
                               "ORDER BY f.root_id,f.folder_id,f.path LIMIT 50");
        rows.bind(1, started);
        while (rows.step()) files.push_back({rows.integer(0), std::filesystem::path(toWide(rows.text(1)))});
    }
    if (files.empty()) {
        store_
            .write([&](sqlite::Database& db) {
                if (stateOf(db, kRunKey) != started) return;
                setState(db, kRunKey, std::nullopt);
                setState(db, kAutoKey, std::nullopt);
                setState(db, kCompletedKey, options_.now());
            })
            .get();
        log::info("file check: every file is checked");
        return false;
    }
    const auto running = [&] {
        auto db = store_.openReader();
        return !stop.stop_requested() && stateOf(db, kRunKey) == started;
    };
    for (const auto& file : files) {
        if (!running()) return false;
        const auto mustGiveWay = [&] {
            const auto reads = options_.playback();
            const bool wait = monthly ? !reads.files.empty() : backgroundPace(reads, file.path) == BackgroundPace::Wait;
            return wait || store_.scanProgress().scans > 0;
        };
        while (mustGiveWay()) {
            if (stop.stop_requested()) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        FileVerdict verdict;
        {
            const auto turn = library::diskTurns().turn(file.path);
            verdict = checkFile(file.path, options_.decoders(), [&] { return stop.stop_requested() || mustGiveWay(); });
        }
        if (verdict.cancelled) return false;
        std::error_code error;
        // A file gone with its storage is left for the next check rather than reported.
        if (verdict.kind == FileProblemKind::Unreadable && !std::filesystem::exists(file.path, error)) verdict.kind.reset();
        if (verdict.kind) log::warn("file check: %s: %s", toUtf8(file.path.wstring()).c_str(), verdict.detail.c_str());
        store_
            .write([&](sqlite::Database& db) {
                if (stateOf(db, kRunKey) != started) return;
                auto save =
                    db.prepare("INSERT OR REPLACE INTO file_checks(file_id,checked_at,run,problem,detail) VALUES(?,?,?,?,?)");
                save.bind(1, file.id).bind(2, options_.now()).bind(3, started);
                if (verdict.kind)
                    save.bind(4, int64_t(*verdict.kind)).bind(5, verdict.detail);
                else
                    save.bindNull(4).bindNull(5);
                save.run();
            })
            .get();
    }
    return true;
}

} // namespace camel::server
