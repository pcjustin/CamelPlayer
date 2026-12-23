// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Library/LibraryIdentity.h"

#include <algorithm>
#include <limits>
#include <set>
#include <chrono>
#include <mutex>
#include <string>
#include <unordered_map>

#include "Common/TrackPart.h"
#include "Common/platform/FileHandle.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Sha256.h"
#include "Common/platform/Storage.h"
#include "Common/util/AsciiCase.h"
#include "Server/Library/LibraryStore.h"
#include "Server/Library/LibraryText.h"

namespace camel::server::library {
namespace {

bool sourceGone(const std::string& source, const std::string& destination, const std::string& root, const FileVersion& prior,
                bool listed) {
    const auto rootPath = pathFromUtf8(root);
    const platform::FileHandle rootFolder(rootPath, platform::OpenFor::Listing, platform::Links::OpenedThemselves);
    if (!rootFolder) return false;
    const auto resolved = rootFolder.finalPath();
    if (!resolved || !sameIgnoringAsciiCase(rootPath, *resolved) || !platform::isFolderItself(rootFolder)) return false;
    if (source == destination) return true;
    // Renamed only in case or composition: the old spelling still opens the file, but the scan listed the new one alone.
    if (!listed && foldedFileName(source) == foldedFileName(destination)) return true;
    const auto sourcePath = pathFromUtf8(source);
    const platform::FileHandle sourceFile(sourcePath, platform::OpenFor::Attributes, platform::Links::OpenedThemselves);
    if (!sourceFile) return platform::meansMissing(sourceFile.error());
    return !prior.volumeKey.empty() && !platform::versionOf(sourceFile, sourcePath).sameFile(prior);
}

constexpr const char* kMetadata =
    "title,album,album_artist,artist,composer,genre,year,track_number,track_total,disc_number,disc_total,"
    "format,sample_rate,bits_per_sample,channels,total_frames,length_estimated,embedded_cover,lyrics,"
    "rg_track_gain,rg_track_peak,rg_album_gain,rg_album_peak,"
    "title_norm,album_norm,artist_norm,title_sort,album_sort,artist_sort,title_sort_tag,album_sort_tag,artist_sort_tag,"
    "album_artist_sort_tag";

void merge(sqlite::Database& db, int64_t prior, int64_t current) {
    db.prepare("DELETE FROM tracks WHERE file_id=? AND NOT EXISTS(SELECT 1 FROM tracks WHERE file_id=?)")
        .bind(1, prior)
        .bind(2, current)
        .run();
    db.prepare(std::string("UPDATE tracks SET (") + kMetadata + ")=(SELECT " + kMetadata +
               " FROM tracks WHERE file_id=?) WHERE file_id=? AND EXISTS(SELECT 1 FROM tracks WHERE file_id=?)")
        .bind(1, current)
        .bind(2, prior)
        .bind(3, current)
        .run();
    auto oldTrack = db.prepare("SELECT id FROM tracks WHERE file_id=?");
    auto newTrack = db.prepare("SELECT id FROM tracks WHERE file_id=?");
    if (oldTrack.bind(1, prior).step() && newTrack.bind(1, current).step()) {
        db.prepare("DELETE FROM track_values WHERE track_id=?").bind(1, oldTrack.integer(0)).run();
        db.prepare("INSERT INTO track_values(track_id,field,position,value,value_norm,sort_key,sort_source) "
                   "SELECT ?,field,position,value,value_norm,sort_key,sort_source FROM track_values WHERE track_id=?")
            .bind(1, oldTrack.integer(0))
            .bind(2, newTrack.integer(0))
            .run();
        db.prepare("DELETE FROM track_tags WHERE track_id=?").bind(1, oldTrack.integer(0)).run();
        db.prepare("INSERT INTO track_tags(track_id,field,position,value,sort_source) "
                   "SELECT ?,field,position,value,sort_source FROM track_tags WHERE track_id=?")
            .bind(1, oldTrack.integer(0))
            .bind(2, newTrack.integer(0))
            .run();
    }
    db.prepare("UPDATE tracks SET file_id=? WHERE file_id=? AND NOT EXISTS(SELECT 1 FROM tracks WHERE file_id=?)")
        .bind(1, prior)
        .bind(2, current)
        .bind(3, prior)
        .run();
    db.prepare("DELETE FROM tracks WHERE file_id=?").bind(1, current).run();
    for (const auto* table : {"covers", "playlist_items", "queue"})
        db.prepare(std::string("UPDATE ") + table + " SET file_id=? WHERE file_id=?").bind(1, prior).bind(2, current).run();
    db.prepare("UPDATE files SET available=0 WHERE id=?").bind(1, current).run();
    db.prepare(
          "UPDATE files SET (folder_id,root_id,path,name,kind,size,mtime,volume_serial,file_index,created,volume_key,"
          "last_seen,cue_sheet)=(SELECT folder_id,root_id,path,name,kind,size,mtime,volume_serial,file_index,created,volume_key,"
          "last_seen,cue_sheet FROM files WHERE id=?),content_hash=CASE WHEN size=(SELECT size FROM files WHERE id=?) "
          "AND mtime=(SELECT mtime FROM files WHERE id=?) THEN COALESCE((SELECT content_hash FROM files WHERE "
          "id=?),content_hash) "
          "ELSE (SELECT content_hash FROM files WHERE id=?) END,available=1 WHERE id=?")
        .bind(1, current)
        .bind(2, current)
        .bind(3, current)
        .bind(4, current)
        .bind(5, current)
        .bind(6, prior)
        .run();
    db.prepare("UPDATE queue SET path=(SELECT path FROM files WHERE id=?) WHERE file_id=?").bind(1, prior).bind(2, prior).run();
    // Keep the provisional tombstone, but exclude it from future identity matches.
    db.prepare("UPDATE files SET content_hash=NULL,volume_key=NULL,file_index=NULL,identity_state=2 WHERE id=?")
        .bind(1, current)
        .run();
}

} // namespace

FileVersion fileVersion(const std::filesystem::path& path) {
    const platform::FileHandle file(path, platform::OpenFor::Attributes, platform::Links::OpenedThemselves);
    if (!file) throw std::runtime_error("cannot read file identity: " + utf8Of(path));
    return platform::versionOf(file, path);
}

// Kept a minute for each path: background work asks for the storage of the file it reads and of each playing file
// between its chunks, every 20 ms while it waits, and a local file's takes two system calls, 1.5 ms a check.
std::string storageKey(const std::filesystem::path& track) {
    if (track.empty()) return {};
    const auto path = audioFileOf(track);
    struct Known {
        std::string key;
        std::chrono::steady_clock::time_point at;
    };
    static std::mutex mutex;
    static std::unordered_map<std::filesystem::path, Known> known;
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard lock(mutex);
        if (const auto found = known.find(path); found != known.end() && now - found->second.at < std::chrono::minutes(1))
            return found->second.key;
    }
    auto key = platform::storageIdentity(path);
    std::lock_guard lock(mutex);
    if (known.size() >= 4096) known.clear(); // a scan asks for each of its files once
    known[path] = {key, now};
    return key;
}

FileVersion storedVersion(const sqlite::Statement& row, int column) {
    return {row.integer(column),  row.integer(column + 1), row.integer(column + 2),
            row.blob(column + 3), row.integer(column + 4), row.text(column + 5)};
}

std::optional<std::vector<uint8_t>> fileDigest(const std::filesystem::path& path, const FileVersion& expected,
                                               const CancellationToken& token, const std::function<bool()>& playbackActive,
                                               Fingerprint kind) {
    constexpr int64_t kSample = int64_t{64} * 1024;
    constexpr uint8_t kSampledKind = 1;
    if (token.cancelled() || (playbackActive && playbackActive())) return std::nullopt;
    const bool full = kind == Fingerprint::Full;
    const platform::FileHandle file(path, full ? platform::OpenFor::SequentialReading : platform::OpenFor::ScatteredReading,
                                    platform::Links::OpenedThemselves);
    if (!file || platform::versionOf(file, path) != expected) throw std::runtime_error("file changed before fingerprinting");
    platform::Sha256 hash;
    std::vector<uint8_t> buffer(full ? 1 << 20 : kSample);
    int64_t total = 0;
    // False when cancelled or when playback needs the storage.
    const auto hashRange = [&](int64_t offset, int64_t length) {
        if (!file.seek(uint64_t(offset))) throw std::runtime_error("cannot seek fingerprint source");
        for (int64_t left = length; left > 0;) {
            if (token.cancelled() || (playbackActive && playbackActive())) return false;
            const auto bytes = file.read(buffer.data(), size_t(std::min<int64_t>(left, int64_t(buffer.size()))));
            if (!bytes) throw std::runtime_error("cannot read fingerprint source");
            if (!*bytes) break;
            hash.update(buffer.data(), *bytes);
            total += int64_t(*bytes);
            left -= int64_t(*bytes);
        }
        return true;
    };
    if (full) {
        if (!hashRange(0, std::numeric_limits<int64_t>::max())) return std::nullopt;
    } else {
        hash.update(&expected.size, sizeof expected.size);
        const int64_t head = std::min(expected.size, kSample), tail = std::max(head, expected.size - kSample);
        if (!hashRange(0, head) || !hashRange(tail, expected.size - tail)) return std::nullopt;
        total += tail - head; // the unread middle
    }
    if (total != expected.size || platform::versionOf(file, path) != expected || fileVersion(path) != expected)
        throw std::runtime_error("file changed during fingerprinting");
    if (token.cancelled() || (playbackActive && playbackActive())) return std::nullopt;
    std::vector<uint8_t> digest;
    if (!full) digest.push_back(kSampledKind);
    const auto sum = hash.finish();
    digest.insert(digest.end(), sum.begin(), sum.end());
    return digest;
}

size_t reconcileMoves(sqlite::Database& db, const std::vector<int64_t>& added) {
    std::set<int64_t> incoming;
    auto pending = db.prepare("SELECT id FROM files WHERE identity_state=1 AND available=1");
    while (pending.step()) incoming.insert(pending.integer(0));
    size_t moved = 0;
    for (const auto current : added) {
        auto next = db.prepare("SELECT path,kind,size,mtime,volume_serial,file_index,created,volume_key,content_hash "
                               "FROM files WHERE id=? AND available=1");
        if (!next.bind(1, current).step()) continue;
        auto stats = db.prepare("SELECT 1 FROM stats WHERE file_id=? UNION ALL SELECT 1 FROM play_events WHERE file_id=?");
        if (stats.bind(1, current).bind(2, current).step()) continue;
        const auto destination = next.text(0), kind = next.text(1);
        const auto currentVersion = storedVersion(next, 2);
        std::vector<int64_t> candidates;
        if (!currentVersion.volumeKey.empty()) {
            auto matches = db.prepare("SELECT id FROM files WHERE volume_key=? AND file_index=? AND created=? AND kind=?");
            matches.bind(1, currentVersion.volumeKey).bind(2, currentVersion.index).bind(3, currentVersion.created).bind(4, kind);
            size_t arrivals = 0;
            while (matches.step()) {
                const int64_t id = matches.integer(0);
                arrivals += incoming.contains(id);
                if (!incoming.contains(id)) candidates.push_back(id);
            }
            if (arrivals != 1) candidates.clear();
        }
        if (candidates.empty() && !next.blob(8).empty()) {
            auto matches = db.prepare("SELECT id FROM files WHERE content_hash=? AND kind=? AND size=?");
            matches.bind(1, next.blob(8)).bind(2, kind).bind(3, currentVersion.size);
            size_t arrivals = 0;
            while (matches.step()) {
                arrivals += incoming.contains(matches.integer(0));
                if (!incoming.contains(matches.integer(0))) candidates.push_back(matches.integer(0));
            }
            if (arrivals != 1) candidates.clear();
            auto unknown = db.prepare("SELECT 1 FROM files WHERE kind=? AND size=? AND content_hash IS NULL "
                                      "AND id<>? AND identity_state<>2 LIMIT 1");
            if (unknown.bind(1, kind).bind(2, currentVersion.size).bind(3, current).step()) candidates.clear();
        }
        if (candidates.size() != 1) continue;
        const int64_t prior = candidates.front();
        auto old = db.prepare("SELECT files.path,roots.path,files.size,files.mtime,volume_serial,file_index,created,volume_key,"
                              "files.available FROM files JOIN roots ON roots.id=files.root_id WHERE files.id=? AND roots.removed IS NULL");
        if (!old.bind(1, prior).step()) continue;
        try {
            if (fileVersion(pathFromUtf8(destination)) != currentVersion ||
                !sourceGone(old.text(0), destination, old.text(1), storedVersion(old, 2), old.integer(8) != 0))
                continue;
        } catch (const std::exception&) {
            continue;
        }
        merge(db, prior, current);
        moved++;
    }
    // A file written anew and renamed over the one at its path, as taggers do, has another ID and other content: it takes
    // over the record its path had, unless that file is still in the library elsewhere, which the moves above follow.
    // The files no longer there are read once: no index finds one by its path, and a first scan adds every file.
    struct Gone {
        int64_t id = 0;
        std::string kind, root;
        FileVersion version;
    };
    std::unordered_multimap<std::string, Gone> gone;
    if (!added.empty()) {
        auto rows = db.prepare("SELECT files.path,files.kind,files.id,roots.path,files.size,files.mtime,volume_serial,"
                               "file_index,created,volume_key FROM files JOIN roots ON roots.id=files.root_id "
                               "WHERE files.available=0 AND files.identity_state<>2 AND roots.removed IS NULL");
        while (rows.step()) gone.emplace(rows.text(0), Gone{rows.integer(2), rows.text(1), rows.text(3), storedVersion(rows, 4)});
    }
    for (const auto current : added) {
        if (gone.empty()) break;
        auto next = db.prepare("SELECT path,kind,size,mtime,volume_serial,file_index,created,volume_key "
                               "FROM files WHERE id=? AND available=1");
        if (!next.bind(1, current).step()) continue;
        auto stats = db.prepare("SELECT 1 FROM stats WHERE file_id=? UNION ALL SELECT 1 FROM play_events WHERE file_id=?");
        if (stats.bind(1, current).bind(2, current).step()) continue;
        const auto destination = next.text(0);
        const auto kind = next.text(1);
        const auto [first, last] = gone.equal_range(destination);
        const auto matching = [&](const auto& entry) { return entry.second.kind == kind; };
        const auto found = std::find_if(first, last, matching);
        if (found == last || std::count_if(first, last, matching) > 1) continue;
        const int64_t prior = found->second.id;
        const auto root = found->second.root;
        const auto priorVersion = found->second.version;
        if (!priorVersion.volumeKey.empty()) {
            auto elsewhere = db.prepare("SELECT 1 FROM files WHERE available=1 AND volume_key=? AND file_index=? AND created=?");
            if (elsewhere.bind(1, priorVersion.volumeKey).bind(2, priorVersion.index).bind(3, priorVersion.created).step())
                continue;
        }
        try {
            if (fileVersion(pathFromUtf8(destination)) != storedVersion(next, 2) ||
                !sourceGone(destination, destination, root, priorVersion, false))
                continue;
        } catch (const std::exception&) {
            continue;
        }
        merge(db, prior, current);
        db.prepare("DELETE FROM file_checks WHERE file_id=?").bind(1, prior).run();
        const auto nextVersion = storedVersion(next, 2);
        if (nextVersion.size != priorVersion.size || nextVersion.mtime != priorVersion.mtime)
            db.prepare("UPDATE tracks SET rg_analysis_gain=NULL,rg_analysis_peak=NULL,rg_analysis_album_gain=NULL,"
                       "rg_analysis_album_peak=NULL WHERE file_id=?")
                .bind(1, prior)
                .run();
        // Written anew, the file is added again; a move above keeps its added time.
        db.prepare("UPDATE files SET added=(SELECT added FROM files WHERE id=?) WHERE id=?")
            .bind(1, current)
            .bind(2, prior)
            .run();
        gone.erase(found);
        moved++;
    }
    return moved;
}

} // namespace camel::server::library
