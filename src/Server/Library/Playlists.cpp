// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#include "Server/Library/Playlists.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <set>
#include <stdexcept>
#include <optional>
#include <unordered_map>
#include <sqlite3.h>

#include "Common/TrackPart.h"
#include "Common/platform/Files.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Storage.h"
#include "Common/platform/TextEncoding.h"
#include "Common/platform/TextFolding.h"
#include "Server/Library/LibraryScanner.h"
#include "Server/Library/LibraryViews.h"

namespace camel::server {
namespace {

constexpr const char* kTrackColumns =
    "t.file_id,(f.available=1 AND r.online=1 AND r.removed IS NULL),"
    "CASE WHEN t.sample_rate>0 THEN (coalesce(t.end_frame,t.total_frames,0)-t.start_frame)*1000/t.sample_rate ELSE 0 END,"
    "f.path ";
constexpr const char* kTrackJoins = " JOIN files f ON f.id=t.file_id JOIN roots r ON r.id=f.root_id "
                                    "LEFT JOIN albums al ON al.id=t.album_id ";
// Album, then disc and track number; the file name orders tracks without numbers.
constexpr const char* kNaturalOrder = " ORDER BY "
                                      "coalesce(al.sort_key,t.album_sort),t.album_id,(coalesce(t.disc_set,nullif(t.disc_number,0)"
                                      ",1)+t.disc_shift),t.track_number,f.path";

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

struct Resolved {
    LibraryTrackKey track;
    std::string source;
    int64_t durationMs = 0;
};

struct Expansion {
    std::vector<Resolved> tracks;
    int64_t unavailable = 0, duplicates = 0;
    std::string firstName;
};

// A path source (a queue entry) uses the usual path form and case; the library stores the extended, case-folded form.
void bindPathKeys(sqlite::Statement& statement, const std::string& path) {
    statement.bind(1, utf8Of(spelledLibraryPath(pathFromUtf8(path)))).bind(2, platform::lowercased(path));
}

// A track without a title tag is named after its file.
std::string trackName(sqlite::Statement& row) {
    if (!row.step()) return {};
    if (!row.text(0).empty()) return row.text(0);
    return utf8Of(pathFromUtf8(row.text(1)).stem());
}

std::string sourceName(sqlite::Database& db, const PlaylistSource& source) {
    switch (source.kind) {
    case PlaylistSource::Kind::Folder: {
        auto row = db.prepare("SELECT path,coalesce(name,'') FROM folders WHERE id=?");
        if (!row.bind(1, source.id).step()) return {};
        return row.text(1).empty() ? utf8Of(pathFromUtf8(row.text(0)).filename()) : row.text(1);
    }
    case PlaylistSource::Kind::Album: {
        auto row = db.prepare("SELECT title FROM albums WHERE id=?");
        return row.bind(1, source.id).step() ? row.text(0) : std::string{};
    }
    case PlaylistSource::Kind::Track: {
        auto row = db.prepare("SELECT coalesce(t.title,''),coalesce(f.name,'') FROM tracks t JOIN files f ON f.id=t.file_id "
                              "WHERE t.file_id=?");
        row.bind(1, source.track.file);
        return trackName(row);
    }
    case PlaylistSource::Kind::Year:
        return std::to_string(source.id);
    case PlaylistSource::Kind::Path: {
        auto row = db.prepare("SELECT coalesce(t.title,''),coalesce(f.name,'') FROM tracks t JOIN files f ON f.id=t.file_id "
                              "WHERE f.path IN (?1,?2) AND f.available=1");
        bindPathKeys(row, source.value);
        return trackName(row);
    }
    default:
        return source.value;
    }
}

Expansion expand(sqlite::Database& db, const std::vector<PlaylistSource>& sources, const CancellationToken& token) {
    sqlite3_progress_handler(
        db.handle(), 1000, [](void* context) { return static_cast<const CancellationToken*>(context)->cancelled() ? 1 : 0; },
        const_cast<CancellationToken*>(&token));
    Expansion out;
    std::set<int64_t> seen;
    const std::string select = std::string("SELECT ") + kTrackColumns;
    for (const auto& source : sources) {
        if (token.cancelled()) throw std::runtime_error("playlist selection cancelled");
        sqlite::Statement rows = [&] {
            switch (source.kind) {
            case PlaylistSource::Kind::Folder: {
                auto s = db.prepare("WITH RECURSIVE sub(id) AS (SELECT ? UNION ALL SELECT d.id FROM folders d JOIN sub "
                                    "ON d.parent_id=sub.id) " +
                                    select + "FROM tracks t" + kTrackJoins + "WHERE f.folder_id IN sub" + kNaturalOrder);
                s.bind(1, source.id);
                return s;
            }
            case PlaylistSource::Kind::Album: {
                auto s = db.prepare(select + "FROM tracks t" + kTrackJoins + "WHERE t.album_id=?" + kNaturalOrder);
                s.bind(1, source.id);
                return s;
            }
            case PlaylistSource::Kind::Track: {
                auto s = db.prepare(select + "FROM tracks t" + kTrackJoins + "WHERE t.file_id=?");
                s.bind(1, source.track.file);
                return s;
            }
            case PlaylistSource::Kind::Year: {
                auto s = db.prepare(select + "FROM tracks t" + kTrackJoins + "WHERE t.year=?" + kNaturalOrder);
                s.bind(1, source.id);
                return s;
            }
            case PlaylistSource::Kind::Path: {
                auto s = db.prepare(select + "FROM tracks t" + kTrackJoins + "WHERE f.path IN (?1,?2) AND f.available=1");
                bindPathKeys(s, source.value);
                return s;
            }
            default: {
                const char* field = source.kind == PlaylistSource::Kind::Artist     ? "artist"
                                    : source.kind == PlaylistSource::Kind::Composer ? "composer"
                                                                                    : "genre";
                // Tracks without multivalue rows match their single-valued column.
                auto s = db.prepare(select + "FROM tracks t" + kTrackJoins +
                                    "WHERE EXISTS(SELECT 1 FROM track_values v WHERE v.track_id=t.id AND v.field=?1 AND "
                                    "v.value=?2) OR (NOT EXISTS(SELECT 1 FROM track_values v WHERE v.track_id=t.id AND "
                                    "v.field=?1) AND t." +
                                    field + "=?2)" + kNaturalOrder);
                s.bind(1, std::string_view(field)).bind(2, source.value);
                return s;
            }
            }
        }();
        if (out.firstName.empty()) out.firstName = sourceName(db, source);
        bool found = false;
        while (rows.step()) {
            found = true;
            const LibraryTrackKey track{rows.integer(0)};
            if (!rows.integer(1)) {
                ++out.unavailable;
            } else if (!seen.insert(track.file).second) {
                ++out.duplicates;
            } else {
                out.tracks.push_back({track, rows.text(3), rows.integer(2)});
            }
        }
        if (!found && source.kind == PlaylistSource::Kind::Path) ++out.unavailable; // a file outside the library
    }
    return out;
}

std::string uniqueName(sqlite::Database& db, const std::string& base, int64_t except = 0) {
    auto taken = db.prepare("SELECT 1 FROM playlists WHERE name=? AND id<>?");
    for (int n = 1;; ++n) {
        const auto candidate = n == 1 ? base : base + " (" + std::to_string(n) + ")";
        taken.reset();
        if (!taken.bind(1, candidate).bind(2, except).step()) return candidate;
    }
}

int64_t insertPlaylist(sqlite::Database& db, const std::string& base) {
    const auto now = nowMs();
    db.prepare("INSERT INTO playlists(name,created,modified,revision) VALUES(?,?,?,1)")
        .bind(1, uniqueName(db, base.empty() ? std::string("Playlist") : base))
        .bind(2, now)
        .bind(3, now)
        .run();
    return db.lastInsertId();
}

// Appends after the last item and returns the new item ids.
std::vector<int64_t> appendItems(sqlite::Database& db, int64_t playlist, const std::vector<PlaylistEntry>& entries) {
    int64_t position =
        db.scalar("SELECT coalesce(MAX(position)+1,0) FROM playlist_items WHERE playlist_id=" + std::to_string(playlist)).value();
    auto insert = db.prepare("INSERT INTO playlist_items(playlist_id,position,file_id,source_description,added) "
                             "VALUES(?,?,?,?,?)");
    const auto now = nowMs();
    std::vector<int64_t> ids;
    ids.reserve(entries.size());
    for (const auto& entry : entries) {
        insert.reset();
        insert.bind(1, playlist).bind(2, position++);
        if (entry.track)
            insert.bind(3, entry.track->file);
        else
            insert.bindNull(3);
        insert.bind(4, entry.source).bind(5, now).run();
        ids.push_back(db.lastInsertId());
    }
    return ids;
}

void renumber(sqlite::Database& db, const std::vector<int64_t>& ordered) {
    auto update = db.prepare("UPDATE playlist_items SET position=? WHERE id=?");
    for (size_t i = 0; i < ordered.size(); ++i) {
        update.reset();
        update.bind(1, int64_t(i)).bind(2, ordered[i]).run();
    }
}

std::vector<int64_t> orderedItems(sqlite::Database& db, int64_t playlist) {
    std::vector<int64_t> ids;
    auto rows = db.prepare("SELECT id FROM playlist_items WHERE playlist_id=? ORDER BY position");
    rows.bind(1, playlist);
    while (rows.step()) ids.push_back(rows.integer(0));
    return ids;
}

// Checks the expected revision and returns the next one, which the caller's change records.
int64_t bump(sqlite::Database& db, int64_t playlist, std::optional<int64_t> expected) {
    auto row = db.prepare("SELECT revision FROM playlists WHERE id=?");
    if (!row.bind(1, playlist).step()) throw std::invalid_argument("unknown playlist");
    if (expected && *expected != row.integer(0)) throw std::runtime_error("playlist changed since it was read");
    const int64_t revision = row.integer(0) + 1;
    db.prepare("UPDATE playlists SET revision=?,modified=? WHERE id=?")
        .bind(1, revision)
        .bind(2, nowMs())
        .bind(3, playlist)
        .run();
    return revision;
}

std::string playlistName(sqlite::Database& db, int64_t playlist) {
    auto row = db.prepare("SELECT name FROM playlists WHERE id=?");
    return row.bind(1, playlist).step() ? row.text(0) : std::string{};
}

std::vector<PlaylistEntry> entries(const std::vector<Resolved>& tracks) {
    std::vector<PlaylistEntry> out;
    out.reserve(tracks.size());
    for (const auto& t : tracks) out.push_back({t.track, t.source});
    return out;
}

std::string defaultName(const Expansion& expansion, size_t sources) {
    if (sources <= 1) return expansion.firstName;
    return expansion.firstName + " +" + std::to_string(sources - 1);
}

std::u16string playlistText(std::string bytes, bool utf8) {
    if (bytes.starts_with("\xEF\xBB\xBF")) bytes.erase(0, 3);
    return platform::utf16FromUtf8(utf8 || platform::isUtf8(bytes) ? bytes : platform::utf8FromSystemEncoding(bytes));
}

// `path` relative to `folder` when both are on one drive or share; Windows compares the parts without case. A Mac's path
// does not name its drive: `storage` is the folder's.
std::filesystem::path relativeTo(const std::filesystem::path& path, const std::filesystem::path& folder,
                                 [[maybe_unused]] const std::string& storage) {
    const auto same = [](const std::filesystem::path& a, const std::filesystem::path& b) {
        return platform::lowercasedPath(a).native() == platform::lowercasedPath(b).native();
    };
    if (!same(path.root_name(), folder.root_name())) return path;
#if !defined(_WIN32)
    if (platform::storageIdentity(path) != storage) return path;
#endif
    auto p = path.begin(), f = folder.begin();
    while (p != path.end() && f != folder.end() && same(*p, *f)) ++p, ++f;
    std::filesystem::path relative;
    for (; f != folder.end(); ++f)
        if (!f->empty()) relative /= L"..";
    for (; p != path.end(); ++p) relative /= *p;
    if (relative.empty()) return path;
    return *relative.native().begin() == '#' ? std::filesystem::path(L".") / relative : relative;
}

} // namespace

SelectionPreview previewSelection(const LibraryStore& store, const std::vector<PlaylistSource>& sources,
                                  const CancellationToken& token) {
    auto db = store.openReader();
    db.exec("BEGIN");
    const auto expansion = expand(db, sources, token);
    db.exec("COMMIT");
    SelectionPreview out{int64_t(expansion.tracks.size()), 0, expansion.unavailable, expansion.duplicates};
    for (const auto& t : expansion.tracks) out.durationMs += t.durationMs;
    return out;
}

PlaylistChange createPlaylist(LibraryStore& store, std::string name, const std::vector<PlaylistSource>& sources,
                              const CancellationToken& token) {
    if (sources.empty()) throw std::invalid_argument("a playlist needs a selection");
    auto reader = store.openReader();
    reader.exec("BEGIN");
    const auto expansion = expand(reader, sources, token);
    reader.exec("COMMIT");
    if (name.empty()) name = defaultName(expansion, sources.size());
    PlaylistChange change;
    store
        .write([&](sqlite::Database& db) {
            change.playlist = insertPlaylist(db, name);
            change.undo.items = appendItems(db, change.playlist, entries(expansion.tracks));
            change.name = playlistName(db, change.playlist);
            change.revision = 1;
        })
        .get();
    change.added = int64_t(expansion.tracks.size());
    change.skippedUnavailable = expansion.unavailable;
    change.skippedDuplicates = expansion.duplicates;
    change.undo = {change.playlist, change.revision, true, std::move(change.undo.items)};
    return change;
}

PlaylistChange addToPlaylist(LibraryStore& store, int64_t playlist, std::optional<int64_t> revision,
                             const std::vector<PlaylistSource>& sources, const CancellationToken& token) {
    if (sources.empty()) throw std::invalid_argument("nothing to add");
    auto reader = store.openReader();
    reader.exec("BEGIN");
    const auto expansion = expand(reader, sources, token);
    reader.exec("COMMIT");
    PlaylistChange change;
    change.playlist = playlist;
    change.skippedUnavailable = expansion.unavailable;
    change.skippedDuplicates = expansion.duplicates;
    store
        .write([&](sqlite::Database& db) {
            change.revision = bump(db, playlist, revision);
            std::set<int64_t> present;
            auto existing = db.prepare("SELECT file_id FROM playlist_items WHERE playlist_id=? AND file_id IS NOT NULL");
            existing.bind(1, playlist);
            while (existing.step()) present.insert(existing.integer(0));
            std::vector<PlaylistEntry> added;
            for (const auto& t : expansion.tracks) {
                if (present.contains(t.track.file))
                    ++change.skippedExisting;
                else
                    added.push_back({t.track, t.source});
            }
            change.undo.items = appendItems(db, playlist, added);
            change.name = playlistName(db, playlist);
        })
        .get();
    change.added = int64_t(change.undo.items.size());
    change.undo.playlist = playlist;
    change.undo.revision = change.revision;
    return change;
}

PlaylistChange savePlaylist(LibraryStore& store, std::string name, const std::vector<PlaylistEntry>& items) {
    PlaylistChange change;
    store
        .write([&](sqlite::Database& db) {
            change.playlist = insertPlaylist(db, name);
            change.undo.items = appendItems(db, change.playlist, items);
            change.name = playlistName(db, change.playlist);
            change.revision = 1;
        })
        .get();
    change.added = int64_t(items.size());
    change.undo = {change.playlist, change.revision, true, std::move(change.undo.items)};
    return change;
}

PlaylistChange editPlaylist(LibraryStore& store, const PlaylistEdit& edit) {
    PlaylistChange change;
    change.playlist = edit.playlist;
    store
        .write([&](sqlite::Database& db) {
            change.revision = bump(db, edit.playlist, edit.revision);
            switch (edit.kind) {
            case PlaylistEdit::Kind::Rename:
                if (edit.name.empty()) throw std::invalid_argument("a playlist needs a name");
                db.prepare("UPDATE playlists SET name=? WHERE id=?")
                    .bind(1, uniqueName(db, edit.name, edit.playlist))
                    .bind(2, edit.playlist)
                    .run();
                break;
            case PlaylistEdit::Kind::Delete:
                db.prepare("DELETE FROM playlists WHERE id=?").bind(1, edit.playlist).run();
                change.revision = 0;
                return;
            case PlaylistEdit::Kind::Remove: {
                auto remove = db.prepare("DELETE FROM playlist_items WHERE id=? AND playlist_id=?");
                for (const auto id : edit.items) {
                    remove.reset();
                    remove.bind(1, id).bind(2, edit.playlist).run();
                }
                renumber(db, orderedItems(db, edit.playlist));
                break;
            }
            case PlaylistEdit::Kind::Move: {
                const std::set<int64_t> moving(edit.items.begin(), edit.items.end());
                std::vector<int64_t> rest, moved;
                for (const auto id : orderedItems(db, edit.playlist)) (moving.contains(id) ? moved : rest).push_back(id);
                if (moved.size() != moving.size()) throw std::invalid_argument("item is not in this playlist");
                const auto at = rest.begin() + std::clamp<int64_t>(edit.position, 0, int64_t(rest.size()));
                rest.insert(at, moved.begin(), moved.end());
                renumber(db, rest);
                break;
            }
            case PlaylistEdit::Kind::Sort: {
                static const std::vector<std::vector<const char*>> keys = {
                    {"t.title_sort"},
                    {"t.artist_sort"},
                    {"t.album_sort"},
                    {"a.artist_sort_key"},
                    {"t.year"},
                    {"(coalesce(t.disc_set,nullif(t.disc_number,0),1)+t.disc_shift)", "t.track_number"},
                    {"CASE WHEN t.sample_rate>0 THEN (coalesce(t.end_frame,t.total_frames,0)-t.start_frame)*1000/t.sample_rate "
                     "END"},
                    {"i.added"}};
                // Entries without library metadata sort last; equal keys keep their current order.
                std::string order = "(t.id IS NULL)";
                for (const auto* column : keys[size_t(edit.key)])
                    order += std::string(",") + column + (edit.descending ? " DESC" : "");
                auto rows = db.prepare("SELECT i.id FROM playlist_items i LEFT JOIN tracks t ON t.file_id=i.file_id "
                                       "LEFT JOIN albums a ON a.id=t.album_id WHERE i.playlist_id=? ORDER BY " +
                                       order + ",i.position");
                rows.bind(1, edit.playlist);
                std::vector<int64_t> ordered;
                while (rows.step()) ordered.push_back(rows.integer(0));
                renumber(db, ordered);
                break;
            }
            }
            change.name = playlistName(db, edit.playlist);
        })
        .get();
    return change;
}

bool undoPlaylistChange(LibraryStore& store, const PlaylistUndo& undo) {
    bool undone = false;
    store
        .write([&](sqlite::Database& db) {
            auto row = db.prepare("SELECT revision FROM playlists WHERE id=?");
            if (!row.bind(1, undo.playlist).step() || row.integer(0) != undo.revision) return;
            if (undo.created) {
                db.prepare("DELETE FROM playlists WHERE id=?").bind(1, undo.playlist).run();
            } else {
                auto remove = db.prepare("DELETE FROM playlist_items WHERE id=? AND playlist_id=?");
                for (const auto id : undo.items) {
                    remove.reset();
                    remove.bind(1, id).bind(2, undo.playlist).run();
                }
                renumber(db, orderedItems(db, undo.playlist));
                bump(db, undo.playlist, undo.revision);
            }
            undone = true;
        })
        .get();
    return undone;
}

PlaylistChange importPlaylistFile(LibraryStore& store, const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open playlist file: " + utf8Of(file));
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto text = playlistText(bytes, platform::lowercasedPath(file.extension()) == ".m3u8");

    // A line is looked up through the files.path index: the whole library's paths, read and folded for every import,
    // took 0.4 s for a library of 86,541 files. Unavailable files keep their identity, so their entries return with
    // their root; those are read only when a line is not found among the available ones.
    auto db = store.openReader();
    auto available = db.prepare("SELECT id FROM files WHERE path=? AND kind='audio' AND available=1");
    auto cut = db.prepare("SELECT id,path FROM files WHERE parent_id=? AND available=1 ORDER BY subsong");
    std::optional<std::unordered_map<std::string, int64_t>> away;
    const auto find = [&](const std::string& path) -> std::optional<int64_t> {
        available.reset();
        if (available.bind(1, path).step()) return available.integer(0);
        if (!away) {
            away.emplace();
            auto rows = db.prepare("SELECT id,path FROM files WHERE kind='audio' AND available=0");
            while (rows.step()) (*away)[platform::lowercased(rows.text(1))] = rows.integer(0);
        }
        const auto found = away->find(platform::lowercased(path));
        return found == away->end() ? std::nullopt : std::optional(found->second);
    };
    const auto folder = std::filesystem::absolute(file).parent_path();
    std::vector<PlaylistEntry> entries;
    int64_t urls = 0;
    for (size_t start = 0, end = 0; start < text.size(); start = end + 1) {
        end = std::min(text.find(u'\n', start), text.size());
        auto line = std::u16string_view(text).substr(start, end - start);
        const auto first = line.find_first_not_of(u" \t\r\uFEFF");
        if (first == std::u16string_view::npos || line[first] == u'#') continue;
        line = line.substr(first, line.find_last_not_of(u" \t\r") + 1 - first);
        if (line.find(u"://") != std::u16string_view::npos) {
            ++urls;
            continue;
        }
        const auto pathOf = [&](std::filesystem::path path) {
            if (path.is_relative()) path = folder / path;
            return path.make_preferred().lexically_normal();
        };
        const auto fileOf = [&](const std::filesystem::path& path) {
            auto found = find(utf8Of(spelledLibraryPath(path)));
            if (!found) found = find(utf8Of(platform::lowercasedPath(path)));
            if (std::error_code error; !found && std::filesystem::exists(path, error)) {
                try {
                    found = find(utf8Of(canonicalLibraryPath(path))); // a mapped drive for a share, a link
                } catch (const std::exception&) {
                }
            }
            return found;
        };
        auto path = pathOf(line);
        auto found = fileOf(path);
        // A list written on Windows. A Mac's file name may hold a backslash, so the line is first taken as it is.
        if (!found && std::filesystem::path::preferred_separator == '/' && line.find(u'\\') != std::u16string_view::npos) {
            std::u16string slashes(line);
            std::ranges::replace(slashes, u'\\', u'/');
            const auto other = pathOf(slashes);
            found = fileOf(other);
            if (found) path = other;
        }
        // A file a CUE sheet has cut is listed as its tracks.
        cut.reset();
        bool tracks = false;
        for (cut.bind(1, found.value_or(0)); cut.step(); tracks = true)
            entries.push_back({LibraryTrackKey{cut.integer(0)}, cut.text(1)});
        if (!tracks) entries.push_back({found ? std::optional(LibraryTrackKey{*found}) : std::nullopt, utf8Of(path)});
    }
    cut.reset();
    available.reset(); // no read stays open over the write
    auto change = savePlaylist(store, utf8Of(file.stem()), entries);
    change.skippedUnavailable = urls;
    return change;
}

std::string playlistFileText(const LibraryStore& store, int64_t playlist, const std::filesystem::path& folder) {
    const auto storage = folder.empty() ? std::string() : platform::storageIdentity(folder);
    std::string out = "#EXTM3U\r\n";
    auto db = store.openReader();
    for (int64_t offset = 0;;) {
        const auto page = playlistItems(store, playlist, offset, 500);
        for (const auto& item : page.items) {
            // The stored path is case-folded; a library file is spelled as it is on disk, its folders included.
            const auto onDisk = item.track ? libraryStoredPath(db, item.track->file) : std::nullopt;
            auto path = platform::usualSpelling(pathFromUtf8(onDisk.value_or(item.path)));
            if (!onDisk && !item.name.empty() && !trackPart(path)) path.replace_filename(pathFromUtf8(item.name));
            auto title = item.title.empty() ? utf8Of(audioFileOf(path).stem()) : item.title;
            if (!item.artist.empty()) title.insert(0, item.artist + " - ");
            std::replace_if(title.begin(), title.end(), [](char c) { return c == '\r' || c == '\n'; }, ' ');
            out += "#EXTINF:" + std::to_string(item.durationMs > 0 ? (item.durationMs + 500) / 1000 : -1) + "," + title + "\r\n";
            out += utf8Of(folder.empty() ? path : relativeTo(path, folder, storage)) + "\r\n";
        }
        offset += int64_t(page.items.size());
        if (page.items.empty() || offset >= page.total) break;
    }
    return out;
}

void exportPlaylistFile(const LibraryStore& store, int64_t playlist, const std::filesystem::path& file) {
    const auto target = std::filesystem::absolute(file);
    const auto out = playlistFileText(store, playlist, target.parent_path());
    auto temporary = target;
    temporary += L".tmp";
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        stream.write(out.data(), std::streamsize(out.size()));
        stream.close();
        if (!stream) throw std::runtime_error("cannot write playlist file: " + utf8Of(target));
    }
    if (platform::replaceFile(temporary, target)) {
        std::filesystem::remove(temporary);
        throw std::runtime_error("cannot write playlist file: " + utf8Of(target));
    }
}

std::vector<PlaylistSummary> listPlaylists(const LibraryStore& store) {
    auto db = store.openReader();
    auto rows = db.prepare("SELECT p.id,p.revision,(SELECT COUNT(*) FROM playlist_items i WHERE i.playlist_id=p.id),"
                           "p.created,p.modified,p.name FROM playlists p ORDER BY p.name,p.id");
    std::vector<PlaylistSummary> out;
    while (rows.step())
        out.push_back({rows.integer(0), rows.integer(1), rows.integer(2), rows.integer(3), rows.integer(4), rows.text(5)});
    return out;
}

PlaylistPage playlistItems(const LibraryStore& store, int64_t playlist, int64_t offset, int64_t limit) {
    if (offset < 0 || limit < 1 || limit > 500) throw std::invalid_argument("invalid playlist page range");
    auto db = store.openReader();
    db.exec("BEGIN");
    PlaylistPage page;
    page.playlist = playlist;
    auto header =
        db.prepare("SELECT revision,(SELECT COUNT(*) FROM playlist_items WHERE playlist_id=?1) FROM playlists WHERE id=?1");
    if (!header.bind(1, playlist).step()) throw std::invalid_argument("unknown playlist");
    page.revision = header.integer(0);
    page.total = header.integer(1);
    auto rows = db.prepare(
        "SELECT i.id,i.position,i.added,i.file_id,i.source_description,coalesce(t.title,''),"
        "coalesce(t.artist,''),coalesce(t.album,''),"
        "CASE WHEN t.sample_rate>0 THEN (coalesce(t.end_frame,t.total_frames,0)-t.start_frame)*1000/t.sample_rate ELSE 0 END,"
        "coalesce(t.id IS NOT NULL AND f.available=1 AND r.online=1 AND r.removed IS NULL,0),"
        "coalesce(f.path,i.source_description),coalesce(f.name,''),coalesce(s.favorite,0) "
        "FROM playlist_items i LEFT JOIN tracks t ON t.file_id=i.file_id LEFT JOIN stats s ON s.file_id=i.file_id "
        "LEFT JOIN files f ON f.id=i.file_id LEFT JOIN roots r ON r.id=f.root_id "
        "WHERE i.playlist_id=? AND i.position>=? ORDER BY i.position LIMIT ?"); // positions run 0..n-1
    rows.bind(1, playlist).bind(2, offset).bind(3, limit);
    while (rows.step()) {
        PlaylistItem item;
        item.id = rows.integer(0);
        item.position = rows.integer(1);
        item.added = rows.integer(2);
        if (!rows.isNull(3)) item.track = LibraryTrackKey{rows.integer(3)};
        item.source = rows.text(4);
        item.title = rows.text(5);
        item.artist = rows.text(6);
        item.album = rows.text(7);
        item.durationMs = rows.integer(8);
        item.available = rows.integer(9) != 0;
        item.path = rows.text(10);
        item.name = rows.text(11);
        item.favorite = rows.integer(12) != 0;
        page.items.push_back(std::move(item));
    }
    db.exec("COMMIT");
    return page;
}

} // namespace camel::server
