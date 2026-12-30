// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#include "Server/Library/LibraryViews.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cwctype>
#include <functional>
#include <iterator>
#include <list>
#include <memory>
#include <mutex>
#include <random>
#include <ranges>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <sqlite3.h>

#include "Common/TrackPart.h"
#include "Common/platform/FileHandle.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Storage.h"
#include "Common/platform/SystemInfo.h"
#include "Common/platform/TextEncoding.h"
#include "Server/Library/DiskTurns.h"
#include "Server/Library/LibraryText.h"

namespace camel::server {
namespace {

constexpr const char* kJoins = " JOIN files f ON f.id=t.file_id JOIN roots r ON r.id=f.root_id ";
constexpr const char* kHiddenDuplicate =
    "EXISTS(SELECT 1 FROM hidden_duplicates h JOIN files k ON k.path=h.kept AND k.available=1 JOIN roots kr ON "
    "kr.id=k.root_id AND kr.online=1 AND kr.removed IS NULL WHERE h.path=f.path)";
constexpr const char* kVisible = " f.available=1 AND r.online=1 AND r.removed IS NULL AND NOT "
                                 "EXISTS(SELECT 1 FROM hidden_duplicates h JOIN files k ON k.path=h.kept AND k.available=1 "
                                 "JOIN roots kr ON kr.id=k.root_id AND kr.online=1 AND kr.removed IS NULL WHERE h.path=f.path) ";
constexpr const char* kDuration =
    "CASE WHEN t.sample_rate>0 THEN (coalesce(t.end_frame,t.total_frames,0)-t.start_frame)*1000/t.sample_rate ELSE 0 END";
constexpr const char* kTrackColumns =
    "t.id,t.file_id,coalesce(t.title,''),coalesce(t.artist,''),coalesce(t.album,''),f.path,coalesce(t.format,''),"
    "coalesce(t.year,0),CASE WHEN t.disc_shift>0 OR t.disc_set IS NOT NULL OR (coalesce(t.disc_number,0)=0 AND "
    "(SELECT disc_count FROM albums WHERE id=t.album_id)>1) THEN "
    "coalesce(t.disc_set,nullif(t.disc_number,0),1)+t.disc_shift ELSE coalesce(t.disc_number,0) END,"
    "coalesce(t.track_number,0),coalesce(f.name,'')||iif(f.subsong,printf(' #%02d',f.subsong),''),coalesce(s.favorite,0),";
constexpr const char* kStats = " LEFT JOIN stats s ON s.file_id=t.file_id ";

// A reader transaction with cancellation; the revision check makes every page of one listing come from one library state.
struct Query {
    sqlite::Database db;
    uint64_t revision = 0;
    // The revision less its favorite marks, for the orders no mark changes: re-sorting every listing after a mark took
    // 0.8 s on a library of 86,541 files.
    uint64_t orderRevision = 0;

    Query(const LibraryStore& store, std::optional<uint64_t> expected, const CancellationToken& token) : db(store.openReader()) {
        if (token.cancelled()) throw std::runtime_error("library query cancelled");
        sqlite3_progress_handler(
            db.handle(), 1000, [](void* context) { return static_cast<const CancellationToken*>(context)->cancelled() ? 1 : 0; },
            const_cast<CancellationToken*>(&token));
        db.exec("BEGIN");
        revision = uint64_t(db.scalar("SELECT value FROM library_revision WHERE id=1").value_or(0));
        if (expected && *expected != revision) throw LibraryRevisionChanged();
        orderRevision = revision - uint64_t(db.scalar("SELECT value FROM app_state WHERE key='favorite_marks'").value_or(0));
    }
    ~Query() {
        try {
            db.exec("COMMIT");
        } catch (...) {
        }
    }
};

void checkRange(int64_t offset, int64_t limit) {
    if (offset < 0 || limit < 1 || limit > 500) throw std::invalid_argument("invalid library page range");
}

std::string literal(const std::string& text) {
    std::string out = "'";
    for (char c : text) {
        out.push_back(c);
        if (c == '\'') out.push_back(c);
    }
    return out + "'";
}

const char* fieldName(LibraryGroupField field) {
    return field == LibraryGroupField::Artist ? "artist" : field == LibraryGroupField::Composer ? "composer" : "genre";
}

// Tracks without multivalue rows match their single-valued column.
std::string groupCondition(const LibraryGroupFilter& filter) {
    if (filter.field == LibraryGroupField::Year) {
        size_t used = 0;
        const auto year = std::stoll(filter.value, &used);
        if (used != filter.value.size()) throw std::invalid_argument("invalid year filter");
        return " AND t.year=" + std::to_string(year);
    }
    const std::string field = literal(fieldName(filter.field)), value = literal(filter.value);
    return " AND (EXISTS(SELECT 1 FROM track_values v WHERE v.track_id=t.id AND v.field=" + field + " AND v.value=" + value +
           ") OR (NOT EXISTS(SELECT 1 FROM track_values v WHERE v.track_id=t.id AND v.field=" + field + ") AND t." +
           fieldName(filter.field) + "=" + value + "))";
}

LibraryTrackRow trackRow(sqlite::Statement& rows) {
    return {rows.integer(0),  {rows.integer(1)}, rows.text(2),         rows.text(3),    rows.text(4),
            rows.text(5),     rows.text(6),      rows.integer(7),      rows.integer(8), rows.integer(9),
            rows.integer(12), rows.text(10),     rows.integer(11) != 0};
}

LibraryAlbum album(sqlite::Statement& rows) {
    return {rows.integer(0), rows.integer(1), rows.text(2),    rows.text(3),    rows.integer(4),
            rows.integer(5), rows.integer(6), rows.integer(7), rows.integer(8), rows.integer(9) != 0};
}

// Each listing's full order for one library revision, so a deep page is a slice instead of an OFFSET walk over the
// whole library; a scan or edit changes the revision and therefore builds a new order.
template <class T>
std::shared_ptr<const std::vector<T>> ordered(const LibraryStore& store, uint64_t revision, const std::string& listing,
                                              const std::function<std::vector<T>()>& build) {
    struct Entry {
        std::string key;
        std::shared_ptr<const std::vector<T>> order;
    };
    static std::mutex mutex;
    static std::list<Entry> entries;
    const auto key = utf8Of(store.path()) + "|" + std::to_string(revision) + "|" + listing;
    {
        std::lock_guard lock(mutex);
        for (auto it = entries.begin(); it != entries.end(); ++it)
            if (it->key == key) {
                entries.splice(entries.begin(), entries, it);
                return entries.front().order;
            }
    }
    auto order = std::make_shared<const std::vector<T>>(build());
    std::lock_guard lock(mutex);
    entries.push_front({key, order});
    if (entries.size() > 16) entries.pop_back(); // an artist page keeps three: its tracks and two album rows
    return order;
}

std::vector<int64_t> ids(sqlite::Database& db, const std::string& sql) {
    std::vector<int64_t> out;
    auto rows = db.prepare(sql);
    while (rows.step()) out.push_back(rows.integer(0));
    return out;
}

std::string idList(const std::vector<int64_t>& order, int64_t offset, int64_t limit) {
    std::string list;
    for (int64_t i = offset; i < std::min<int64_t>(offset + limit, int64_t(order.size())); ++i)
        list += (list.empty() ? "" : ",") + std::to_string(order[size_t(i)]);
    return list;
}

// Rows of a slice come back in key order; this restores the listing order.
template <class T, class Id>
std::vector<T> inOrder(const std::vector<int64_t>& order, int64_t offset, int64_t limit, std::vector<T> rows, Id id) {
    std::unordered_map<int64_t, size_t> index;
    for (size_t i = 0; i < rows.size(); ++i) index.emplace(id(rows[i]), i);
    std::vector<T> out;
    for (int64_t i = offset; i < std::min<int64_t>(offset + limit, int64_t(order.size())); ++i)
        if (const auto found = index.find(order[size_t(i)]); found != index.end()) out.push_back(std::move(rows[found->second]));
    return out;
}

constexpr const char* kAlbumColumns =
    "a.id,coalesce(a.folder_id,0),coalesce(a.title,''),coalesce(a.album_artist,''),coalesce(a.year,0),COUNT(*),"
    "coalesce(MAX(CASE WHEN t.disc_shift>0 OR t.disc_set IS NOT NULL THEN "
    "coalesce(t.disc_set,nullif(t.disc_number,0),1)+t.disc_shift ELSE t.disc_number END),1),"
    "coalesce(MIN(f.added),a.added),SUM(";
constexpr const char* kAlbumFavorite = "),MAX(coalesce(s.album_favorite,0))";

// The library's names for one revision, read once, so album artists divide as track credits do.
std::shared_ptr<const LibraryNameSplitter> namesAt(const LibraryStore& store, Query& q) {
    static std::mutex mutex;
    static std::string key;
    static std::shared_ptr<const LibraryNameSplitter> names;
    const auto wanted = utf8Of(store.path()) + "|" + std::to_string(q.revision);
    std::lock_guard lock(mutex);
    if (!names || key != wanted) {
        names = std::make_shared<const LibraryNameSplitter>(loadLibraryNames(q.db));
        key = wanted;
    }
    return names;
}

// Albums whose album artist credits `name`, visible or not.
std::string creditedAlbums(const LibraryStore& store, Query& q, const std::string& name) {
    std::string ids;
    std::shared_ptr<const LibraryNameSplitter> names;
    auto rows = q.db.prepare("SELECT id,album_artist FROM albums WHERE instr(album_artist,?)>0");
    rows.bind(1, name);
    while (rows.step()) {
        if (rows.text(1) != name) {
            if (!names) names = namesAt(store, q);
            const auto credited = names->names(rows.text(1));
            if (std::find(credited.begin(), credited.end(), name) == credited.end()) continue;
        }
        ids += (ids.empty() ? "" : ",") + std::to_string(rows.integer(0));
    }
    return ids;
}

// The visible tracks a filter matches, as groupCondition does, read once per library revision. The lookup index finds
// the tracks holding the value among their values; only the single-column match walks every track.
std::shared_ptr<const std::vector<int64_t>> groupTracks(const LibraryStore& store, Query& q, const LibraryGroupFilter& filter) {
    const auto condition = groupCondition(filter);
    return ordered<int64_t>(store, q.orderRevision, "groupTracks|" + condition, [&] {
        const std::string from = std::string("SELECT t.id FROM tracks t") + kJoins + "WHERE" + kVisible;
        if (filter.field == LibraryGroupField::Year) return ids(q.db, from + condition);
        const std::string column = fieldName(filter.field), field = literal(column), value = literal(filter.value);
        return ids(q.db, from + " AND t.id IN (SELECT track_id FROM track_values WHERE field=" + field +
                             " AND value_norm=" + literal(normalizeLibrarySearch(filter.value)) + " AND value=" + value +
                             " UNION ALL SELECT id FROM tracks c WHERE c." + column + "=" + value +
                             " AND NOT EXISTS(SELECT 1 FROM track_values v WHERE v.track_id=c.id AND v.field=" + field + "))");
    });
}

std::string albumCondition(const LibraryStore& store, Query& q, const LibraryGroupFilter& filter) {
    if (filter.role == LibraryAlbumRole::Any || filter.field == LibraryGroupField::Genre ||
        filter.field == LibraryGroupField::Year)
        return groupCondition(filter);
    const auto own = creditedAlbums(store, q, filter.value);
    if (filter.role == LibraryAlbumRole::Own) return " AND a.id IN (" + own + ")";
    const auto tracks = groupTracks(store, q, filter);
    return " AND t.id IN (" + idList(*tracks, 0, int64_t(tracks->size())) + ") AND a.id NOT IN (" + own + ")";
}

} // namespace

std::string libraryDisplayPath(const std::string& key) {
    const auto path = pathFromUtf8(key);
    if (const auto part = trackPart(path))
        return libraryDisplayPath(utf8Of(part->file)) + CAMEL_LIBRARY_SEPARATOR + utf8Of(path.filename());
    const platform::FileHandle file(path, platform::OpenFor::Attributes);
    return utf8Of(platform::usualSpelling(file ? platform::spellingOnDisk(file.finalPath().value_or(path)) : path));
}

std::optional<std::string> libraryStoredPath(sqlite::Database& db, int64_t file) {
    auto row = db.prepare("SELECT f.name,f.folder_id,coalesce(r.display,''),f.path FROM files f JOIN roots r ON "
                          "r.id=f.root_id WHERE f.id=? AND f.name IS NOT NULL");
    if (!row.bind(1, file).step() || row.text(2).empty()) return std::nullopt;
    std::vector<std::string> names{row.text(0)};
    // The root's own folder has no parent; its spelling is the root's display path.
    auto folder = db.prepare("SELECT parent_id,name FROM folders WHERE id=?");
    for (int64_t id = row.integer(1);;) {
        folder.reset();
        if (!folder.bind(1, id).step()) return std::nullopt;
        if (folder.isNull(0)) break;
        names.push_back(folder.text(1));
        id = folder.integer(0);
    }
    std::string path = row.text(2);
    for (const auto& name : std::views::reverse(names)) path += CAMEL_LIBRARY_SEPARATOR + name;
    if (const auto key = pathFromUtf8(row.text(3)); trackPart(key)) path += CAMEL_LIBRARY_SEPARATOR + utf8Of(key.filename());
    return path;
}

std::string libraryFolderName(const std::string& display) {
    const auto name = pathFromUtf8(display).filename();
    return name.empty() ? display : utf8Of(name);
}

std::string libraryLocation(const std::string& key) {
    auto display = libraryDisplayPath(key);
    if (display.size() < 2 || display[1] != ':') return display;
    const std::string drive{char(std::toupper(static_cast<unsigned char>(display[0]))), ':'};
    std::string out;
    if (const auto computer = platform::computerName(); !computer.empty()) out = computer + " › ";
    out += "[" + drive + "]";
    if (const auto label = platform::volumeLabel(pathFromUtf8(drive + "\\")); !label.empty()) out += " " + label;
    for (const auto& part : pathFromUtf8(display).relative_path()) out += " › " + utf8Of(part);
    return out;
}

namespace {
// A stored key as text, for rows a scan has not named yet: no access to the music storage.
std::string keyText(const std::string& key) {
    return utf8Of(platform::usualSpelling(pathFromUtf8(key)));
}
// A root's display path and location as its scan recorded them; before that, a local root asks its own disk and a
// share shows its key, so listing roots never waits for the network.
std::pair<std::string, std::string> rootText(const std::string& key, const std::string& display, const std::string& location) {
    if (!display.empty()) return {display, location.empty() ? display : location};
    const auto text = keyText(key);
    if (text.starts_with(R"(\)")) return {text, text};
    return {libraryDisplayPath(key), libraryLocation(key)};
}
} // namespace

namespace {

constexpr const char* kAlbumOrders[] = {"a.sort_key", "a.artist_sort_key,a.sort_key", "coalesce(a.year,0) DESC,a.sort_key",
                                        "coalesce(MIN(f.added),a.added) DESC,a.sort_key"}; // an album joined with its first file

std::string albumsFrom(const std::string& condition) {
    return std::string(" FROM albums a JOIN tracks t ON t.album_id=a.id") + kJoins + kStats + "WHERE" + kVisible + condition;
}

// A group's name, track, album and sort key for each visible track.
std::string groupValues(LibraryGroupField field) {
    if (field == LibraryGroupField::Year)
        return std::string("SELECT CAST(t.year AS TEXT) name,t.id track,t.album_id album,-t.year sort FROM tracks t") + kJoins +
               "WHERE" + kVisible + " AND t.year>0";
    const std::string column = fieldName(field);
    const std::string sortFallback = field == LibraryGroupField::Artist ? "t.artist_sort" : "NULL";
    return "SELECT coalesce(nullif(v.value,''),t." + column + ") name,t.id track,t.album_id album,coalesce(v.sort_key," +
           sortFallback + ") sort FROM tracks t" + kJoins +
           "LEFT JOIN track_values v ON v.track_id=t.id AND v.field=" + literal(column) + " WHERE" + kVisible;
}

std::unordered_set<std::string> favoriteNames(Query& q, LibraryGroupField field) {
    std::unordered_set<std::string> names;
    if (field != LibraryGroupField::Artist && field != LibraryGroupField::Composer) return names;
    auto rows = q.db.prepare("SELECT name FROM favorite_names WHERE field=?");
    rows.bind(1, std::string_view(fieldName(field)));
    while (rows.step()) names.insert(rows.text(0));
    return names;
}

// Every group of a field with its favorite mark: the groups in order once per change of the library, and their marks
// once per library revision, which a mark changes.
std::shared_ptr<const std::vector<LibraryGroup>> groupsOf(const LibraryStore& store, Query& q, LibraryGroupField field) {
    const auto unmarked = ordered<LibraryGroup>(store, q.orderRevision, "groups|" + std::to_string(int(field)), [&] {
        std::vector<LibraryGroup> out;
        auto rows = q.db.prepare("SELECT name,COUNT(DISTINCT album),COUNT(DISTINCT track) FROM (" + groupValues(field) +
                                 ") WHERE coalesce(name,'')<>'' GROUP BY name ORDER BY min(sort),name");
        while (rows.step()) out.push_back({rows.text(0), rows.integer(1), rows.integer(2), false, field});
        return out;
    });
    return ordered<LibraryGroup>(store, q.revision, "markedGroups|" + std::to_string(int(field)), [&] {
        const auto favorites = favoriteNames(q, field);
        auto out = *unmarked;
        for (auto& group : out) group.favorite = favorites.contains(group.name);
        return out;
    });
}

LibraryGroupPage groupPage(uint64_t revision, const std::vector<LibraryGroup>& groups, int64_t offset, int64_t limit) {
    LibraryGroupPage page;
    page.revision = revision;
    page.total = int64_t(groups.size());
    for (int64_t i = offset; i < std::min<int64_t>(offset + limit, page.total); ++i) page.groups.push_back(groups[size_t(i)]);
    return page;
}

// Labels each position of an ordered list with the last initial whose start does not follow it; `starts` holds where
// "A" … "Z", "あ" and "漢" begin in the list's own ordering, everything before "A" being "#".
template <typename Key> std::vector<LibraryInitial> initialsOf(const std::vector<Key>& keys, const std::vector<Key>& starts) {
    const auto& labels = libraryInitialLabels();
    std::vector<LibraryInitial> out;
    size_t initial = 0;
    for (size_t i = 0; i < keys.size(); ++i) {
        while (initial < starts.size() && !(keys[i] < starts[initial])) ++initial;
        if (out.empty() || out.back().label != labels[initial]) out.push_back({labels[initial], int64_t(i)});
    }
    return out;
}

// Where the initials begin among the library's sort keys in its sort locale: the smaller key of each
// letter's two cases, the smallest kana and the smallest of the Han characters that open the stroke and the
// pronunciation orders.
std::vector<std::vector<uint8_t>> sortKeyStarts(sqlite::Database& db) {
    auto state = db.prepare("SELECT value FROM app_state WHERE key='sort_locale'");
    const std::string locale = state.step() ? state.text(0) : "zh-TW";
    const auto smallest = [&](std::initializer_list<const char*> texts) {
        std::vector<uint8_t> least;
        for (const auto* text : texts) {
            auto key = librarySortKey(text, locale);
            if (least.empty() || key < least) least = std::move(key);
        }
        return least;
    };
    std::vector<std::vector<uint8_t>> starts;
    for (char c = 'A'; c <= 'Z'; ++c)
        starts.push_back(smallest({std::string(1, c).c_str(), std::string(1, char(c + 32)).c_str()}));
    starts.push_back(smallest({"\xE3\x81\x81", "\xE3\x81\x82", "\xE3\x82\xA1", "\xE3\x82\xA2", "\xEF\xBD\xB1"})); // ぁあァアｱ
    starts.push_back(smallest({"\xE4\xB8\x80", "\xE4\xB9\x99", "\xE5\x85\xAB", "\xE5\xB7\xB4", "\xE9\x98\xBF"})); // 一乙八巴阿
    return starts;
}

std::shared_ptr<const std::vector<int64_t>> albumOrder(const LibraryStore& store, Query& q, AlbumSort sort,
                                                       const std::string& condition, bool descending = false) {
    if (descending) {
        const auto ascending = albumOrder(store, q, sort, condition);
        return ordered<int64_t>(store, q.orderRevision, "albumsDescending|" + std::to_string(int(sort)) + "|" + condition,
                                [&] { return std::vector<int64_t>(ascending->rbegin(), ascending->rend()); });
    }
    return ordered<int64_t>(store, q.orderRevision, "albums|" + std::to_string(int(sort)) + "|" + condition, [&] {
        return ids(q.db,
                   "SELECT a.id" + albumsFrom(condition) + " GROUP BY a.id ORDER BY " + kAlbumOrders[size_t(sort)] + ",a.id");
    });
}

LibraryAlbumPage albumPage(const LibraryStore& store, Query& q, AlbumSort sort, const std::optional<LibraryGroupFilter>& filter,
                           int64_t offset, int64_t limit, bool descending = false) {
    const std::string condition = filter ? albumCondition(store, q, *filter) : std::string{};
    const std::string from = albumsFrom(condition);
    const auto order = albumOrder(store, q, sort, condition, descending);
    LibraryAlbumPage page;
    page.revision = q.revision;
    page.total = int64_t(order->size());
    const auto slice = idList(*order, offset, limit);
    if (slice.empty()) return page;
    std::vector<LibraryAlbum> rows;
    auto statement = q.db.prepare(std::string("SELECT ") + kAlbumColumns + kDuration + kAlbumFavorite + from + " AND a.id IN (" +
                                  slice + ") GROUP BY a.id");
    while (statement.step()) rows.push_back(album(statement));
    page.albums = inOrder(*order, offset, limit, std::move(rows), [](const LibraryAlbum& a) { return a.id; });
    return page;
}

std::string favoriteAlbumsFrom() {
    return std::string(" FROM albums a JOIN tracks t ON t.album_id=a.id") + kJoins + kStats + "WHERE" + kVisible;
}

std::shared_ptr<const std::vector<int64_t>> favoriteAlbumOrder(const LibraryStore& store, Query& q) {
    return ordered<int64_t>(store, q.revision, "favoriteAlbums", [&] {
        return ids(q.db, "SELECT a.id" + favoriteAlbumsFrom() +
                             " GROUP BY a.id HAVING MAX(coalesce(s.album_favorite,0))=1 ORDER BY "
                             "MAX(s.album_favorite_at) DESC NULLS LAST,a.sort_key,a.id");
    });
}

std::shared_ptr<const std::vector<int64_t>> trackOrder(const LibraryStore& store, Query& q, TrackSort sort, bool descending,
                                                       const std::string& condition) {
    const std::string direction = descending ? " DESC" : "";
    const std::string orders[] = {
        "t.title_sort" + direction,
        "t.artist_sort" + direction +
            ",t.album_sort,(coalesce(t.disc_set,nullif(t.disc_number,0),1)+t.disc_shift),t.track_number",
        "t.album_sort" + direction + ",(coalesce(t.disc_set,nullif(t.disc_number,0),1)+t.disc_shift),t.track_number",
        "coalesce(t.year,0)" + direction +
            ",t.album_sort,(coalesce(t.disc_set,nullif(t.disc_number,0),1)+t.disc_shift),t.track_number",
        std::string(kDuration) + direction,
        "coalesce(f.added,0)" + direction + ",t.id" + direction};
    return ordered<int64_t>(store, q.orderRevision, "tracks|" + std::to_string(int(sort)) + direction + condition, [&] {
        return ids(q.db, std::string("SELECT t.id FROM tracks t") + kJoins + "WHERE" + kVisible + condition + " ORDER BY " +
                             orders[size_t(sort)] + ",t.id");
    });
}

std::optional<int64_t> positionIn(const std::vector<int64_t>& order, int64_t id) {
    const auto found = std::ranges::find(order, id);
    if (found == order.end()) return std::nullopt;
    return int64_t(found - order.begin());
}

} // namespace

LibraryAlbumPage browseAlbums(const LibraryStore& store, AlbumSort sort, const std::optional<LibraryGroupFilter>& filter,
                              int64_t offset, int64_t limit, std::optional<uint64_t> expectedRevision,
                              const CancellationToken& token, bool descending) {
    checkRange(offset, limit);
    Query q(store, expectedRevision, token);
    return albumPage(store, q, sort, filter, offset, limit, descending);
}

LibraryAlbumPage recentlyPlayedAlbums(const LibraryStore& store, int64_t offset, int64_t limit, const CancellationToken& token) {
    checkRange(offset, limit);
    Query q(store, std::nullopt, token);
    // CROSS JOIN starts from the play events; the planner otherwise walks every track of the library.
    const std::string played = std::string(" FROM play_events e CROSS JOIN tracks t ON t.file_id=e.file_id") + kJoins + "WHERE" +
                               kVisible + " AND t.album_id IS NOT NULL";
    LibraryAlbumPage page;
    page.revision = q.revision;
    page.total = q.db.scalar("SELECT COUNT(DISTINCT t.album_id)" + played).value_or(0);
    // The plays newest first, each album at its latest, up to the page's last album and any played at that same moment:
    // grouping every play of the history to order the albums took 2.4 s for 100,000 plays.
    auto plays = q.db.prepare("SELECT t.album_id,e.started FROM play_events e INDEXED BY play_events_started CROSS JOIN "
                              "tracks t ON t.file_id=e.file_id" +
                              std::string(kJoins) + "WHERE" + kVisible + " AND t.album_id IS NOT NULL ORDER BY e.started DESC");
    std::vector<std::pair<int64_t, int64_t>> latest; // album, its latest play
    std::unordered_set<int64_t> seen;
    const auto wanted = size_t(offset + limit);
    while (plays.step()) {
        const int64_t started = plays.integer(1);
        if (latest.size() >= wanted && started < latest.back().second) break;
        if (seen.insert(plays.integer(0)).second) latest.emplace_back(plays.integer(0), started);
    }
    std::ranges::sort(
        latest, [](const auto& a, const auto& b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
    std::vector<int64_t> order;
    for (auto i = size_t(offset); i < std::min(latest.size(), wanted); ++i) order.push_back(latest[i].first);
    if (order.empty()) return page;
    const auto count = int64_t(order.size());
    std::vector<LibraryAlbum> rows;
    auto statement = q.db.prepare(std::string("SELECT ") + kAlbumColumns + kDuration + kAlbumFavorite +
                                  " FROM albums a JOIN tracks t ON t.album_id=a.id" + kJoins + kStats + "WHERE" + kVisible +
                                  " AND a.id IN (" + idList(order, 0, count) + ") GROUP BY a.id");
    while (statement.step()) rows.push_back(album(statement));
    page.albums = inOrder(order, 0, count, std::move(rows), [](const LibraryAlbum& a) { return a.id; });
    return page;
}

LibraryGroupPage browseGroups(const LibraryStore& store, LibraryGroupField field, bool favoritesOnly, int64_t offset,
                              int64_t limit, std::optional<uint64_t> expectedRevision, const CancellationToken& token) {
    checkRange(offset, limit);
    Query q(store, expectedRevision, token);
    const auto groups = groupsOf(store, q, field);
    if (!favoritesOnly) return groupPage(q.revision, *groups, offset, limit);
    std::vector<LibraryGroup> favorites;
    std::ranges::copy_if(*groups, std::back_inserter(favorites), &LibraryGroup::favorite);
    return groupPage(q.revision, favorites, offset, limit);
}

const std::vector<std::string>& libraryInitialLabels() {
    static const std::vector<std::string> labels = [] {
        std::vector<std::string> out{"#"};
        for (char c = 'A'; c <= 'Z'; ++c) out.emplace_back(1, c);
        out.emplace_back("\xE3\x81\x82"); // あ
        out.emplace_back("\xE6\xBC\xA2"); // 漢
        return out;
    }();
    return labels;
}

std::shared_ptr<const LibraryCreditNames>
libraryCreditNames(const LibraryStore& store, std::shared_ptr<const LibraryCreditNames> cached, const CancellationToken& token) {
    Query q(store, std::nullopt, token);
    if (cached && cached->revision == q.revision) return cached;
    auto names = std::make_shared<LibraryCreditNames>();
    names->revision = q.revision;
    names->splitter = *namesAt(store, q);
    auto artists = q.db.prepare("SELECT DISTINCT value FROM track_values WHERE field='artist'");
    while (artists.step()) names->artists.insert(artists.text(0));
    return names;
}

std::vector<LibraryNamePart> creditParts(const LibraryCreditNames& names, std::string_view credit) {
    auto parts = names.splitter.parts(credit);
    for (auto& part : parts) part.name = part.name && names.artists.contains(part.text);
    return parts;
}

// A name both credited and composing a track counts that track's plays once.
std::vector<ArtistPictureName> artistPictureNames(const LibraryStore& store) {
    auto db = store.openReader();
    auto rows = db.prepare("SELECT p.name,min(f.path) FROM (SELECT DISTINCT name,track FROM (" +
                           groupValues(LibraryGroupField::Artist) + " UNION ALL " + groupValues(LibraryGroupField::Composer) +
                           ")) p JOIN tracks t ON t.id=p.track JOIN files f ON f.id=t.file_id LEFT JOIN stats s ON "
                           "s.file_id=t.file_id WHERE coalesce(p.name,'')<>'' GROUP BY p.name ORDER BY "
                           "EXISTS(SELECT 1 FROM favorite_names n WHERE n.name=p.name) DESC,coalesce(sum(s.play_count),0) "
                           "DESC,p.name");
    std::vector<ArtistPictureName> names;
    while (rows.step()) names.push_back({rows.text(0), pathFromUtf8(rows.text(1))});
    return names;
}

// The jump bar's initials, read once per library revision like the listings' orders: grouping every visible track
// again took 0.4 to 0.7 s for the artists of a library of 86,541 files at each opening of the page.
std::vector<LibraryInitial> groupInitials(const LibraryStore& store, LibraryGroupField field, const CancellationToken& token) {
    if (field == LibraryGroupField::Year) return {};
    Query q(store, std::nullopt, token);
    return *ordered<LibraryInitial>(store, q.orderRevision, "groupInitials|" + std::to_string(int(field)), [&] {
        std::vector<std::vector<uint8_t>> keys;
        auto rows = q.db.prepare("SELECT min(sort) FROM (" + groupValues(field) +
                                 ") WHERE coalesce(name,'')<>'' GROUP BY name ORDER BY min(sort),name");
        while (rows.step()) keys.push_back(rows.blob(0));
        return initialsOf(keys, sortKeyStarts(q.db));
    });
}

std::vector<LibraryInitial> albumInitials(const LibraryStore& store, AlbumSort sort, const CancellationToken& token,
                                          bool descending) {
    if (sort != AlbumSort::Title && sort != AlbumSort::Artist) return {};
    Query q(store, std::nullopt, token);
    if (descending) {
        // Each initial's run, met from its far end: it starts where the next initial's run ended.
        const auto ascending = albumInitials(store, sort, token);
        const auto total = int64_t(albumOrder(store, q, sort, {})->size());
        std::vector<LibraryInitial> out;
        for (size_t i = ascending.size(); i-- > 0;)
            out.push_back({ascending[i].label, total - (i + 1 < ascending.size() ? ascending[i + 1].offset : total)});
        return out;
    }
    return *ordered<LibraryInitial>(store, q.orderRevision, "albumInitials|" + std::to_string(int(sort)), [&] {
        const std::string query = std::string("SELECT ") + (sort == AlbumSort::Title ? "a.sort_key" : "a.artist_sort_key") +
                                  albumsFrom({}) + " GROUP BY a.id ORDER BY " + kAlbumOrders[size_t(sort)] + ",a.id";
        auto rows = q.db.prepare(query);
        std::vector<std::vector<uint8_t>> keys;
        while (rows.step()) keys.push_back(rows.blob(0));
        return initialsOf(keys, sortKeyStarts(q.db));
    });
}

LibraryTrackRowPage browseTrackRows(const LibraryStore& store, TrackSort sort, bool descending,
                                    const std::optional<LibraryGroupFilter>& filter, int64_t offset, int64_t limit,
                                    std::optional<uint64_t> expectedRevision, const CancellationToken& token) {
    checkRange(offset, limit);
    Query q(store, expectedRevision, token);
    const auto order = trackOrder(store, q, sort, descending, filter ? groupCondition(*filter) : std::string{});
    LibraryTrackRowPage page;
    page.revision = q.revision;
    page.total = int64_t(order->size());
    const auto slice = idList(*order, offset, limit);
    if (slice.empty()) return page;
    std::vector<LibraryTrackRow> rows;
    auto statement = q.db.prepare(std::string("SELECT ") + kTrackColumns + kDuration + " FROM tracks t" + kJoins + kStats +
                                  "WHERE t.id IN (" + slice + ")");
    while (statement.step()) rows.push_back(trackRow(statement));
    page.tracks = inOrder(*order, offset, limit, std::move(rows), [](const LibraryTrackRow& t) { return t.id; });
    return page;
}

std::optional<int64_t> albumPosition(const LibraryStore& store, AlbumSort sort, const std::optional<LibraryGroupFilter>& filter,
                                     bool favorites, int64_t album, const CancellationToken& token, bool descending) {
    Query q(store, std::nullopt, token);
    if (favorites) return positionIn(*favoriteAlbumOrder(store, q), album);
    return positionIn(*albumOrder(store, q, sort, filter ? albumCondition(store, q, *filter) : std::string{}, descending), album);
}

std::optional<int64_t> trackRowPosition(const LibraryStore& store, TrackSort sort, bool descending,
                                        const std::optional<LibraryGroupFilter>& filter, int64_t file,
                                        const CancellationToken& token) {
    Query q(store, std::nullopt, token);
    auto track = q.db.prepare("SELECT id FROM tracks WHERE file_id=?");
    if (!track.bind(1, file).step()) return std::nullopt;
    return positionIn(*trackOrder(store, q, sort, descending, filter ? groupCondition(*filter) : std::string{}),
                      track.integer(0));
}

LibraryArtistPage artistPage(const LibraryStore& store, const LibraryGroupFilter& artist, int64_t songs, int64_t albums,
                             const CancellationToken& token) {
    checkRange(0, songs);
    checkRange(0, albums);
    LibraryArtistPage page;
    Query q(store, std::nullopt, token);
    page.revision = q.revision;
    const auto tracks = groupTracks(store, q, artist);
    page.tracks = int64_t(tracks->size());
    if (!tracks->empty()) {
        auto rows = q.db.prepare(std::string("SELECT ") + kTrackColumns + kDuration + " FROM tracks t" + kJoins + kStats +
                                 "WHERE t.id IN (" + idList(*tracks, 0, page.tracks) +
                                 ") ORDER BY coalesce(s.play_count,0) DESC,coalesce(s.listened_ms,0) DESC,"
                                 "coalesce(t.year,0),t.album_sort,(coalesce(t.disc_set,nullif(t.disc_number,0),1)+t.disc_shift),"
                                 "t.track_number,t.id LIMIT ?");
        rows.bind(1, songs);
        while (rows.step()) page.songs.push_back(trackRow(rows));
    }
    auto mark = q.db.prepare("SELECT 1 FROM favorite_names WHERE field=? AND name=?");
    mark.bind(1, std::string_view(fieldName(artist.field))).bind(2, artist.value);
    page.favorite = mark.step();
    auto own = artist, guest = artist;
    own.role = LibraryAlbumRole::Own;
    guest.role = LibraryAlbumRole::Guest;
    page.albums = albumPage(store, q, AlbumSort::Year, own, 0, albums);
    page.appearances = albumPage(store, q, AlbumSort::Year, guest, 0, albums);
    return page;
}

namespace {

std::string playsKey(Query& q) {
    auto plays = q.db.prepare("SELECT coalesce(MAX(id),0)||':'||coalesce(started,0)||':'||COUNT(*)||':'||"
                              "(SELECT coalesce(SUM(play_count),0) FROM stats) FROM play_events");
    plays.step();
    return plays.text(0);
}

LibraryTrackRowPage rowsAt(Query& q, const std::vector<int64_t>& listed, int64_t offset, int64_t limit) {
    LibraryTrackRowPage page;
    page.revision = q.revision;
    page.total = int64_t(listed.size());
    const auto slice = idList(listed, offset, limit);
    if (slice.empty()) return page;
    std::vector<LibraryTrackRow> rows;
    auto statement = q.db.prepare(std::string("SELECT ") + kTrackColumns + kDuration + " FROM tracks t" + kJoins + kStats +
                                  "WHERE t.id IN (" + slice + ")");
    while (statement.step()) rows.push_back(trackRow(statement));
    page.tracks = inOrder(listed, offset, limit, std::move(rows), [](const LibraryTrackRow& t) { return t.id; });
    return page;
}

constexpr const char* kPlayedMonth = "strftime('%Y-%m-01',e.started/1000+e.utc_offset*60,'unixepoch')";
constexpr int64_t kMonthsListed = 12;
constexpr size_t kMonthCovers = 4;

std::string countedPlays(const std::string& startedCondition) {
    return " FROM play_events e INDEXED BY play_events_started CROSS JOIN tracks t ON t.file_id=e.file_id" + std::string(kJoins) +
           "LEFT JOIN albums a ON a.id=t.album_id WHERE" + kVisible + " AND e.counted<>0 AND " + startedCondition;
}

std::string startedMs(const std::string& day, const char* move) {
    return "unixepoch(" + day + ",'" + move + "')*1000";
}

} // namespace

LibraryTrackRowPage smartTracks(const LibraryStore& store, SmartList list, int64_t offset, int64_t limit,
                                std::optional<uint64_t> expectedRevision, const CancellationToken& token) {
    checkRange(offset, limit);
    Query q(store, expectedRevision, token);
    const std::string from = std::string(" FROM tracks t") + kJoins + kStats + "WHERE" + kVisible;
    const auto days =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count() / 86400;
    std::string order;
    switch (list) {
    case SmartList::RecentlyAdded:
        order = "SELECT t.id" + from + " AND f.added>=" + std::to_string((days - 30) * 86400) +
                " ORDER BY f.added "
                "DESC,t.album_sort,(coalesce(t.disc_set,nullif(t.disc_number,0),1)+t.disc_shift),t.track_number,t.id";
        break;
    case SmartList::MostPlayed:
        order = "SELECT t.id" + from + " AND s.play_count>0 ORDER BY s.play_count DESC,s.listened_ms DESC,t.id LIMIT 100";
        break;
    case SmartList::RecentlyPlayed:
        order = "SELECT t.id" + from +
                " AND EXISTS(SELECT 1 FROM play_events e WHERE e.file_id=t.file_id) ORDER BY "
                "(SELECT MAX(e.started) FROM play_events e WHERE e.file_id=t.file_id) DESC,t.id LIMIT 100";
        break;
    case SmartList::Favorites:
        order = "SELECT t.id" + from + " AND s.favorite<>0 ORDER BY s.favorite_at DESC NULLS LAST,t.title_sort,t.id";
        break;
    case SmartList::NeverPlayed:
        order = "SELECT t.id" + from +
                " AND coalesce(s.play_count,0)=0 ORDER BY f.added DESC NULLS LAST,t.album_sort,"
                "(coalesce(t.disc_set,nullif(t.disc_number,0),1)+t.disc_shift),t.track_number,t.id";
        break;
    }
    // Plays and the date do not change the library revision, so they are part of the cached order's key.
    const auto key = "smart|" + std::to_string(int(list)) + "|" + playsKey(q) + "|" + std::to_string(days);
    return rowsAt(q, *ordered<int64_t>(store, q.revision, key, [&] { return ids(q.db, order); }), offset, limit);
}

std::vector<PlayedMonth> playedMonths(const LibraryStore& store, int64_t localNowSeconds, const CancellationToken& token) {
    Query q(store, std::nullopt, token);
    auto oldest = q.db.prepare("SELECT date(?1,'unixepoch','start of month','-'||(?2-1)||' months')");
    oldest.bind(1, localNowSeconds).bind(2, kMonthsListed).step();
    const std::string first = literal(oldest.text(0));
    return *ordered<PlayedMonth>(store, q.revision, "months|" + playsKey(q) + "|" + first, [&] {
        struct Album {
            int64_t id = 0, plays = 0, heardMs = 0;
        };
        std::vector<PlayedMonth> months;
        std::vector<Album> albums;
        const auto chooseCovers = [&] {
            std::ranges::sort(albums, [](const Album& a, const Album& b) {
                return std::tie(b.plays, b.heardMs, a.id) < std::tie(a.plays, a.heardMs, b.id);
            });
            for (size_t i = 0; i < std::min(albums.size(), kMonthCovers); ++i) months.back().covers.push_back(albums[i].id);
            albums.clear();
        };
        auto rows =
            q.db.prepare(std::string("SELECT ") + kPlayedMonth +
                         " m,coalesce(t.album_id,0),a.cover_id IS NOT NULL,COUNT(DISTINCT t.id),COUNT(*),SUM(e.heard_ms)" +
                         countedPlays("e.started>=" + startedMs(first, "-1 day")) + " AND m>=" + first +
                         " GROUP BY m,t.album_id ORDER BY m DESC");
        while (rows.step()) {
            const auto start = rows.text(0);
            if (months.empty() || months.back().start != start) {
                if (!months.empty()) chooseCovers();
                months.push_back({start});
            }
            months.back().tracks += rows.integer(3);
            if (rows.integer(2)) albums.push_back({rows.integer(1), rows.integer(4), rows.integer(5)});
        }
        if (!months.empty()) chooseCovers();
        return months;
    });
}

LibraryTrackRowPage monthTracks(const LibraryStore& store, const std::string& monthStart, int64_t offset, int64_t limit,
                                std::optional<uint64_t> expectedRevision, const CancellationToken& token) {
    checkRange(offset, limit);
    Query q(store, expectedRevision, token);
    const auto month = literal(monthStart);
    const auto listed = ordered<int64_t>(store, q.revision, "month|" + monthStart + "|" + playsKey(q), [&] {
        return ids(q.db,
                   "SELECT t.id" +
                       countedPlays("e.started BETWEEN " + startedMs(month, "-1 day") + " AND " + startedMs(month, "+32 days")) +
                       " AND " + kPlayedMonth + "=" + month + " GROUP BY t.id ORDER BY COUNT(*) DESC,SUM(e.heard_ms) DESC,t.id");
    });
    return rowsAt(q, *listed, offset, limit);
}

LibraryAlbumPage favoriteAlbums(const LibraryStore& store, int64_t offset, int64_t limit,
                                std::optional<uint64_t> expectedRevision, const CancellationToken& token) {
    checkRange(offset, limit);
    Query q(store, expectedRevision, token);
    const std::string from = favoriteAlbumsFrom();
    const auto order = favoriteAlbumOrder(store, q);
    LibraryAlbumPage page;
    page.revision = q.revision;
    page.total = int64_t(order->size());
    const auto slice = idList(*order, offset, limit);
    if (slice.empty()) return page;
    std::vector<LibraryAlbum> rows;
    auto statement = q.db.prepare(std::string("SELECT ") + kAlbumColumns + kDuration + kAlbumFavorite + from + " AND a.id IN (" +
                                  slice + ") GROUP BY a.id");
    while (statement.step()) rows.push_back(album(statement));
    page.albums = inOrder(*order, offset, limit, std::move(rows), [](const LibraryAlbum& a) { return a.id; });
    return page;
}

LibraryGroupPage favoriteArtists(const LibraryStore& store, int64_t offset, int64_t limit,
                                 std::optional<uint64_t> expectedRevision, const CancellationToken& token) {
    checkRange(offset, limit);
    Query q(store, expectedRevision, token);
    const auto favorites = ordered<LibraryGroup>(store, q.revision, "favoriteArtists", [&] {
        std::vector<LibraryGroup> out;
        for (const auto field : {LibraryGroupField::Artist, LibraryGroupField::Composer}) {
            const auto groups = groupsOf(store, q, field);
            std::unordered_map<std::string, const LibraryGroup*> held;
            for (const auto& group : *groups) held.emplace(group.name, &group);
            auto rows = q.db.prepare("SELECT name FROM favorite_names WHERE field=? ORDER BY added DESC,name");
            rows.bind(1, std::string_view(fieldName(field)));
            while (rows.step())
                if (const auto found = held.find(rows.text(0)); found != held.end()) out.push_back(*found->second);
        }
        return out;
    });
    return groupPage(q.revision, *favorites, offset, limit);
}

namespace {

constexpr int64_t kFittingSample = 2000;

std::string jsonList(const std::vector<int64_t>& ids) {
    std::string list = "[";
    for (const auto id : ids) list += (list.size() > 1 ? "," : "") + std::to_string(id);
    return list + "]";
}

double yearWeight(int64_t year, const std::vector<int64_t>& played) {
    if (year <= 0 || played.empty()) return 0.5;
    const auto nearest = std::ranges::min(played | std::views::transform([&](int64_t other) { return std::abs(year - other); }));
    return 1.0 / (1.0 + double(nearest) / 10.0);
}

} // namespace

std::vector<FittingTrack> fittingTracks(sqlite::Database& db, const AutoplayQueue& queue) {
    const std::string played = jsonList(queue.played);
    std::vector<int64_t> years;
    auto year = db.prepare("SELECT DISTINCT year FROM tracks WHERE year>0 AND file_id IN (SELECT value FROM json_each(?1))");
    year.bind(1, played);
    while (year.step()) years.push_back(year.integer(0));

    auto rows = db.prepare(
        std::string(
            "WITH seed AS MATERIALIZED (SELECT id FROM tracks WHERE file_id IN (SELECT value FROM json_each(?1))),"
            "genres AS MATERIALIZED (SELECT value_norm name,count(*)*1.0/(SELECT count(*) FROM seed) share "
            "FROM track_values WHERE field='genre' AND value_norm<>'' AND track_id IN (SELECT id FROM seed) GROUP BY 1),"
            "names AS MATERIALIZED (SELECT DISTINCT value_norm name FROM track_values WHERE field IN ('artist','composer') "
            "AND value_norm<>'' AND track_id IN (SELECT id FROM seed)),"
            "credited AS MATERIALIZED (SELECT DISTINCT v.track_id id FROM names n CROSS JOIN track_values v ON "
            "v.field IN ('artist','composer') AND v.value_norm=n.name),"
            "together AS MATERIALIZED (SELECT id FROM credited UNION SELECT id FROM tracks WHERE album_id IN "
            "(SELECT t.album_id FROM credited c JOIN tracks t ON t.id=c.id)),"
            "beside AS MATERIALIZED (SELECT DISTINCT v.value_norm name FROM together t CROSS JOIN track_values v ON "
            "v.track_id=t.id AND v.field='artist' AND v.value_norm<>''),"
            "fit(id,part) AS (SELECT v.track_id,g.share FROM genres g CROSS JOIN track_values v ON v.field='genre' AND "
            "v.value_norm=g.name UNION ALL SELECT id,1.0 FROM credited UNION ALL SELECT DISTINCT v.track_id,1.0 "
            "FROM beside b CROSS JOIN track_values v ON v.field='artist' AND v.value_norm=b.name),"
            "sampled AS MATERIALIZED (SELECT id,sum(part) part FROM fit GROUP BY id ORDER BY random() LIMIT ?5),"
            "heard AS MATERIALIZED (SELECT o.track_id id FROM tracks t JOIN track_values v ON v.track_id=t.id AND "
            "v.field='artist' CROSS JOIN track_values o ON o.field='artist' AND o.value_norm=v.value_norm "
            "WHERE t.file_id IN (SELECT value FROM json_each(?3))),"
            "likedAlbums AS MATERIALIZED (SELECT t.album_id id FROM stats s JOIN tracks t ON t.file_id=s.file_id "
            "WHERE s.album_favorite<>0),"
            "likedNames AS MATERIALIZED (SELECT v.track_id id FROM favorite_names n CROSS JOIN track_values v ON "
            "v.field=n.field AND v.value=n.name) "
            "SELECT t.file_id,fit.part,coalesce(t.year,0),coalesce(s.play_count,0),coalesce(s.favorite,0)<>0 OR "
            "coalesce(t.album_id IN (SELECT id FROM likedAlbums),0) OR t.id IN (SELECT id FROM likedNames) "
            "FROM sampled fit CROSS JOIN tracks t ON t.id=fit.id") +
        kJoins + kStats + "WHERE" + kVisible +
        "AND t.file_id NOT IN (SELECT value FROM json_each(?2)) "
        "AND NOT EXISTS(SELECT 1 FROM play_events e WHERE e.file_id=t.file_id AND e.started>=?4) "
        "AND t.id NOT IN (SELECT id FROM heard)");
    rows.bind(1, played)
        .bind(2, jsonList(queue.queued))
        .bind(3, jsonList(queue.recent))
        .bind(4, queue.since)
        .bind(5, kFittingSample);
    std::vector<FittingTrack> tracks;
    while (rows.step()) {
        const double plays = double(std::min<int64_t>(rows.integer(3), 10)) / 10.0;
        const double taste = 1.0 + plays + (rows.integer(4) ? 1.0 : 0.0);
        tracks.push_back({rows.integer(0), rows.real(1) * yearWeight(rows.integer(2), years) * taste});
    }
    return tracks;
}

std::optional<std::string> autoplayTrack(sqlite::Database& db, const AutoplayQueue& queue, bool similar) {
    if (const auto fitting = similar ? fittingTracks(db, queue) : std::vector<FittingTrack>{}; !fitting.empty()) {
        const auto weights = fitting | std::views::transform(&FittingTrack::weight) | std::views::common;
        std::discrete_distribution<size_t> any(weights.begin(), weights.end());
        std::random_device random;
        auto picked = db.prepare("SELECT path FROM files WHERE id=?");
        if (picked.bind(1, fitting[any(random)].file).step()) return picked.text(0);
    }
    const std::string from = std::string("SELECT f.path FROM tracks t") + kJoins + "WHERE" + kVisible +
                             "AND t.file_id NOT IN (SELECT value FROM json_each(?1)) ";
    auto fresh = db.prepare(from + "AND NOT EXISTS(SELECT 1 FROM play_events e WHERE e.file_id=t.file_id AND e.started>=?2) "
                                   "ORDER BY random() LIMIT 1");
    fresh.bind(1, jsonList(queue.queued)).bind(2, queue.since);
    if (fresh.step()) return fresh.text(0);
    auto oldest = db.prepare(from + "ORDER BY (SELECT MAX(e.started) FROM play_events e WHERE e.file_id=t.file_id) LIMIT 1");
    oldest.bind(1, jsonList(queue.queued));
    if (oldest.step()) return oldest.text(0);
    return std::nullopt;
}

void markFavoritesChanged(sqlite::Database& db) {
    db.exec("UPDATE library_revision SET value=value+1 WHERE id=1;"
            "INSERT INTO app_state(key,value) VALUES('favorite_marks',1) ON CONFLICT(key) DO UPDATE SET value=value+1");
}

void setArtistFavorite(LibraryStore& store, const std::vector<LibraryGroupFilter>& artists, bool favorite) {
    store
        .write([&](sqlite::Database& db) {
            auto mark = db.prepare(favorite ? "INSERT OR IGNORE INTO favorite_names(field,name,added) VALUES(?1,?2,?3)"
                                            : "DELETE FROM favorite_names WHERE field=?1 AND name=?2");
            const auto at =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
                    .count();
            for (const auto& artist : artists) {
                mark.bind(1, std::string_view(fieldName(artist.field))).bind(2, artist.value);
                if (favorite) mark.bind(3, int64_t(at));
                mark.run();
                mark.reset();
            }
            markFavoritesChanged(db);
        })
        .get();
}

constexpr const char* kAlbumTrackOrder =
    " ORDER BY (coalesce(t.disc_set,nullif(t.disc_number,0),1)+t.disc_shift),t.track_number,f.path";

static sqlite::Statement folderNames(sqlite::Database& db) {
    return db.prepare("SELECT coalesce(p.name,''),coalesce(d.name,'') FROM folders d LEFT JOIN folders p ON p.id=d.parent_id "
                      "WHERE d.id=?");
}

static LibraryAlbumInFolder inFolder(sqlite::Statement& folderNames, LibraryAlbum album) {
    folderNames.reset();
    std::string where;
    if (folderNames.bind(1, album.folder).step())
        where = folderNames.text(0).empty() ? folderNames.text(1) : folderNames.text(0) + " › " + folderNames.text(1);
    return {std::move(album), std::move(where)};
}

std::string mergeTitle(std::string_view title) {
    std::u16string text = platform::utf16FromUtf8(albumTitleWithoutDiscSuffix(title));
    std::u16string out;
    int depth = 0;
    for (const char16_t c : text) {
        if (std::u16string_view(u"([{\x3010\x300C\x300E\xFF08\xFF3B").find(c) != std::u16string_view::npos) {
            ++depth;
        } else if (std::u16string_view(u")]}\x3011\x300D\x300F\xFF09\xFF3D").find(c) != std::u16string_view::npos) {
            depth = std::max(0, depth - 1);
        } else if (depth == 0) {
            out += char16_t(std::towlower(c));
        }
    }
    const auto edge = [](char16_t c) { return std::iswspace(c) || c == u'-' || c == u'_' || c == u'.' || c == u','; };
    while (!out.empty() && edge(out.back())) out.pop_back();
    while (!out.empty() && edge(out.front())) out.erase(out.begin());
    return out.empty() ? std::string(title) : platform::utf8FromUtf16(out);
}

std::vector<LibraryAlbumInFolder> mergeCandidates(const LibraryStore& store, int64_t id, int64_t limit,
                                                  const CancellationToken& token) {
    Query q(store, std::nullopt, token);
    auto self = q.db.prepare("SELECT coalesce(a.title,''),coalesce(a.artist_norm,''),coalesce(d.parent_id,0) FROM albums a "
                             "LEFT JOIN folders d ON d.id=a.folder_id WHERE a.id=?");
    if (!self.bind(1, id).step()) throw std::invalid_argument("unknown album");
    const auto title = mergeTitle(self.text(0));
    const auto artist = self.text(1);
    const auto parent = self.integer(2);
    struct Likely {
        int score;
        int64_t id;
    };
    std::vector<Likely> likely;
    auto rows = q.db.prepare("SELECT a.id,coalesce(a.title,''),coalesce(a.artist_norm,''),coalesce(d.parent_id,0) FROM albums a "
                             "LEFT JOIN folders d ON d.id=a.folder_id WHERE a.id<>?");
    rows.bind(1, id);
    while (rows.step()) {
        const bool sameTitle = mergeTitle(rows.text(1)) == title;
        const bool sameArtist = !artist.empty() && rows.text(2) == artist;
        const bool beside = parent != 0 && rows.integer(3) == parent;
        if (sameTitle || (sameArtist && beside)) likely.push_back({4 * sameTitle + 2 * sameArtist + beside, rows.integer(0)});
    }
    std::ranges::stable_sort(likely, [](const Likely& a, const Likely& b) { return a.score > b.score; });
    if (std::cmp_greater(likely.size(), limit)) likely.resize(size_t(limit));
    std::vector<int64_t> order;
    order.reserve(likely.size());
    for (const auto& l : likely) order.push_back(l.id);
    if (order.empty()) return {};
    std::vector<LibraryAlbum> found;
    auto statement = q.db.prepare(std::string("SELECT ") + kAlbumColumns + kDuration + kAlbumFavorite + albumsFrom({}) +
                                  " AND a.id IN (" + idList(order, 0, int64_t(order.size())) + ") GROUP BY a.id");
    while (statement.step()) found.push_back(album(statement));
    auto folder = folderNames(q.db);
    std::vector<LibraryAlbumInFolder> candidates;
    for (auto& a : inOrder(order, 0, int64_t(order.size()), std::move(found), [](const LibraryAlbum& a) { return a.id; }))
        candidates.push_back(inFolder(folder, std::move(a)));
    return candidates;
}

int64_t albumsMergedInto(const LibraryStore& store, int64_t album) {
    auto db = store.openReader();
    auto row = db.prepare("SELECT COUNT(*) FROM album_merges WHERE main=(SELECT identity FROM albums WHERE id=?)");
    return row.bind(1, album).step() ? row.integer(0) : 0;
}

bool albumHasSplit(const LibraryStore& store, int64_t album) {
    auto db = store.openReader();
    auto row =
        db.prepare("SELECT EXISTS(SELECT 1 FROM track_corrections WHERE split_from=(SELECT identity FROM albums WHERE id=?1)) "
                   "OR EXISTS(SELECT 1 FROM tracks t JOIN files f ON f.id=t.file_id JOIN track_corrections c ON "
                   "c.path=f.path WHERE t.album_id=?1 AND c.split_title IS NOT NULL)");
    return row.bind(1, album).step() && row.integer(0) != 0;
}

LibraryAlbumDetail albumDetail(const LibraryStore& store, int64_t id, const CancellationToken& token) {
    Query q(store, std::nullopt, token);
    LibraryAlbumDetail detail;
    detail.revision = q.revision;
    auto header = q.db.prepare(std::string("SELECT ") + kAlbumColumns + kDuration + kAlbumFavorite +
                               " FROM albums a JOIN tracks t ON "
                               "t.album_id=a.id" +
                               kJoins + kStats + "WHERE a.id=? AND" + kVisible + " GROUP BY a.id");
    if (!header.bind(1, id).step()) throw std::invalid_argument("unknown or unavailable album");
    detail.album = album(header);
    auto rows = q.db.prepare(std::string("SELECT ") + kTrackColumns + kDuration + " FROM tracks t" + kJoins + kStats +
                             "WHERE t.album_id=? AND" + kVisible + kAlbumTrackOrder);
    rows.bind(1, id);
    while (rows.step()) detail.tracks.push_back(trackRow(rows));
    auto formats =
        q.db.prepare(std::string("SELECT coalesce(t.format,''),coalesce(t.bits_per_sample,0),coalesce(t.sample_rate,0),"
                                 "COUNT(*) FROM tracks t") +
                     kJoins + "WHERE t.album_id=? AND" + kVisible + " GROUP BY 1,2,3 ORDER BY 4 DESC,3,2,1");
    formats.bind(1, id);
    while (formats.step())
        detail.formats.push_back({formats.text(0), formats.integer(1), formats.integer(2), formats.integer(3)});
    return detail;
}

std::vector<std::string> albumTrackPaths(const LibraryStore& store, const std::vector<int64_t>& albums,
                                         const CancellationToken& token) {
    Query q(store, std::nullopt, token);
    auto rows = q.db.prepare(std::string("SELECT ") + kTrackColumns + kDuration + " FROM tracks t" + kJoins + kStats +
                             "WHERE t.album_id=? AND" + kVisible + kAlbumTrackOrder);
    std::vector<std::string> paths;
    for (const auto album : albums) {
        rows.bind(1, album);
        while (rows.step()) paths.push_back(trackRow(rows).path);
        rows.reset();
    }
    return paths;
}

namespace {

// The visible tracks in each folder and below it for one library revision, by folder id; folders without any are left
// out.
std::shared_ptr<const std::vector<std::pair<int64_t, int64_t>>> folderTrackCounts(const LibraryStore& store, Query& q) {
    return ordered<std::pair<int64_t, int64_t>>(store, q.orderRevision, "folderCounts", [&] {
        std::unordered_map<int64_t, int64_t> parents, counts;
        auto folders = q.db.prepare("SELECT id,coalesce(parent_id,0) FROM folders");
        while (folders.step()) parents[folders.integer(0)] = folders.integer(1);
        auto rows = q.db.prepare(std::string("SELECT f.folder_id,count(*) FROM tracks t") + kJoins + "WHERE" + kVisible +
                                 "AND f.folder_id IS NOT NULL GROUP BY f.folder_id");
        while (rows.step()) {
            const auto tracks = rows.integer(1);
            int64_t id = rows.integer(0);
            for (int depth = 0; id && depth < 256; ++depth) {
                counts[id] += tracks;
                const auto parent = parents.find(id);
                id = parent == parents.end() ? 0 : parent->second;
            }
        }
        std::vector<std::pair<int64_t, int64_t>> out(counts.begin(), counts.end());
        std::ranges::sort(out);
        return out;
    });
}

std::optional<std::string> pathWithoutSeparator(sqlite::Database& db, int64_t folder) {
    auto row = db.prepare("SELECT rtrim(path,'" CAMEL_LIBRARY_SEPARATOR "') FROM folders WHERE id=?");
    if (!row.bind(1, folder).step()) return std::nullopt;
    return row.text(0);
}

} // namespace

LibraryFolderListing browseFolder(const LibraryStore& store, std::optional<int64_t> folder, const CancellationToken& token) {
    Query q(store, std::nullopt, token);
    LibraryFolderListing listing;
    listing.revision = q.revision;
    listing.folder = folder;
    // Columns: id, path, name, root display, root location.
    const auto entry = [](sqlite::Statement& row, bool isRoot) {
        const auto path = row.text(1);
        if (isRoot) {
            const auto [shown, location] = rootText(path, row.text(3), row.text(4));
            return LibraryFolderEntry{row.integer(0), libraryFolderName(shown), path, location};
        }
        return LibraryFolderEntry{row.integer(0), row.text(2).empty() ? libraryFolderName(path) : row.text(2), path};
    };
    // A path range over the unique files.path index finds the first track below a folder without a LIKE pattern.
    auto folders = folder ? q.db.prepare("SELECT d.id,d.path,coalesce(d.name,''),coalesce(r.display,''),"
                                         "coalesce(r.location,'') FROM folders d JOIN roots r ON r.id=d.root_id "
                                         "WHERE d.parent_id=?1 AND d.path>?2||'" CAMEL_LIBRARY_SEPARATOR
                                         "' AND d.path<?2||'" CAMEL_LIBRARY_PAST_SEPARATOR
                                         "' AND r.removed IS NULL AND r.online=1 AND EXISTS("
                                         "SELECT 1 FROM files f JOIN tracks t ON t.file_id=f.id WHERE f.available=1 "
                                         "AND f.path>d.path||'" CAMEL_LIBRARY_SEPARATOR
                                         "' AND f.path<d.path||'" CAMEL_LIBRARY_PAST_SEPARATOR "') ORDER BY d.path")
                          : q.db.prepare("SELECT d.id,d.path,coalesce(d.name,''),coalesce(r.display,''),"
                                         "coalesce(r.location,'') FROM folders d JOIN roots r ON r.id=d.root_id "
                                         "WHERE d.parent_id IS NULL AND r.removed IS NULL AND r.online=1 ORDER BY d.path");
    if (folder) {
        const auto path = pathWithoutSeparator(q.db, *folder);
        if (!path) throw std::invalid_argument("unknown library folder");
        folders.bind(1, *folder).bind(2, *path);
    }
    const auto counts = folderTrackCounts(store, q);
    while (folders.step()) {
        if (token.cancelled()) throw std::runtime_error("library query cancelled");
        listing.folders.push_back(entry(folders, !folder));
        const auto id = listing.folders.back().id;
        const auto count = std::ranges::lower_bound(*counts, std::pair<int64_t, int64_t>{id, 0});
        if (count != counts->end() && count->first == id) listing.folders.back().tracks = count->second;
    }
    if (folder) {
        auto up = q.db.prepare("SELECT d.id,d.path,coalesce(d.name,''),coalesce(r.display,''),coalesce(r.location,''),"
                               "d.parent_id FROM folders d JOIN roots r ON r.id=d.root_id WHERE d.id=?");
        for (std::optional<int64_t> id = folder; id;) {
            up.reset();
            if (!up.bind(1, *id).step()) throw std::invalid_argument("unknown library folder");
            const std::optional<int64_t> parent = up.isNull(5) ? std::nullopt : std::optional(up.integer(5));
            listing.trail.insert(listing.trail.begin(), entry(up, !parent));
            id = parent;
        }
        auto rows = q.db.prepare(std::string("SELECT ") + kTrackColumns + kDuration + " FROM tracks t" + kJoins + kStats +
                                 "WHERE f.folder_id=? AND" + kVisible +
                                 " ORDER BY (coalesce(t.disc_set,nullif(t.disc_number,0),1)+t.disc_shift),t.track_number,f.path");
        rows.bind(1, *folder);
        while (rows.step()) listing.tracks.push_back(trackRow(rows));
    }
    return listing;
}

std::vector<LibraryTrackRow> folderTracks(const LibraryStore& store, int64_t folder, const CancellationToken& token) {
    Query q(store, std::nullopt, token);
    const auto path = pathWithoutSeparator(q.db, folder);
    if (!path) return {};
    // The folders and tracks below `folder` are each read in one pass over a path range of their index: a library
    // folder holds thousands of folders, and a query for each took most of a minute.
    std::unordered_map<int64_t, std::vector<int64_t>> children; // by parent, in path order
    auto below = q.db.prepare("SELECT id,parent_id FROM folders WHERE path>?1||'" CAMEL_LIBRARY_SEPARATOR
                              "' AND path<?1||'" CAMEL_LIBRARY_PAST_SEPARATOR "' ORDER BY path");
    below.bind(1, *path);
    while (below.step()) children[below.integer(1)].push_back(below.integer(0));
    std::unordered_map<int64_t, std::vector<LibraryTrackRow>> tracks; // by folder
    auto rows =
        q.db.prepare(std::string("SELECT ") + kTrackColumns + kDuration + ",f.folder_id FROM tracks t" + kJoins + kStats +
                     "WHERE f.path>?1||'" CAMEL_LIBRARY_SEPARATOR "' AND f.path<?1||'" CAMEL_LIBRARY_PAST_SEPARATOR "' AND" +
                     kVisible + " ORDER BY (coalesce(t.disc_set,nullif(t.disc_number,0),1)+t.disc_shift),t.track_number,f.path");
    rows.bind(1, *path);
    while (rows.step()) {
        if (token.cancelled()) throw std::runtime_error("library query cancelled");
        tracks[rows.integer(13)].push_back(trackRow(rows));
    }
    std::vector<LibraryTrackRow> out;
    std::vector<std::pair<int64_t, bool>> pending{{folder, false}}; // a folder, and whether its subfolders are listed
    while (!pending.empty()) {
        auto [id, expanded] = pending.back();
        pending.pop_back();
        if (expanded) {
            if (const auto own = tracks.find(id); own != tracks.end()) std::ranges::move(own->second, std::back_inserter(out));
            continue;
        }
        pending.emplace_back(id, true);
        if (const auto subfolders = children.find(id); subfolders != children.end())
            for (const auto subfolder : std::views::reverse(subfolders->second)) pending.emplace_back(subfolder, false);
    }
    return out;
}

std::vector<LibraryTrackRow> folderTracksFrom(const LibraryStore& store, int64_t track, const CancellationToken& token) {
    std::optional<int64_t> top;
    {
        Query q(store, std::nullopt, token);
        auto row = q.db.prepare("WITH RECURSIVE up(id,parent) AS (SELECT d.id,d.parent_id FROM tracks t JOIN files f ON "
                                "f.id=t.file_id JOIN folders d ON d.id=f.folder_id WHERE t.id=? UNION ALL SELECT d.id,"
                                "d.parent_id FROM folders d JOIN up ON d.id=up.parent) SELECT id FROM up WHERE parent IS NULL");
        if (row.bind(1, track).step()) top = row.integer(0);
    }
    if (!top) return {};
    auto tracks = folderTracks(store, *top, token);
    const auto from = std::ranges::find(tracks, track, &LibraryTrackRow::id);
    tracks.erase(tracks.begin(), from);
    return tracks;
}

std::vector<int64_t> fileFolders(const LibraryStore& store, int64_t file) {
    auto db = store.openReader();
    auto rows = db.prepare("WITH RECURSIVE up(id,parent,depth) AS (SELECT d.id,d.parent_id,0 FROM files f JOIN folders d ON "
                           "d.id=f.folder_id WHERE f.id=? UNION ALL SELECT d.id,d.parent_id,up.depth+1 FROM folders d JOIN up ON "
                           "d.id=up.parent) SELECT id FROM up ORDER BY depth DESC");
    rows.bind(1, file);
    std::vector<int64_t> out;
    while (rows.step()) out.push_back(rows.integer(0));
    return out;
}

std::vector<LibraryRootInfo> libraryRoots(const LibraryStore& store) {
    auto db = store.openReader();
    auto rows = db.prepare("SELECT id,path,online,coalesce(last_scan,0),coalesce(display,''),coalesce(location,'') FROM roots "
                           "WHERE removed IS NULL ORDER BY path");
    std::vector<LibraryRootInfo> out;
    while (rows.step()) {
        const auto [shown, location] = rootText(rows.text(1), rows.text(4), rows.text(5));
        out.push_back({rows.integer(0), rows.text(1), libraryFolderName(shown), location, rows.integer(2) != 0, rows.integer(3),
                       library::diskTurns().seeks(pathFromUtf8(rows.text(1)))});
    }
    return out;
}

LibraryRootContents libraryRootContents(const LibraryStore& store, int64_t root) {
    auto db = store.openReader();
    auto row = db.prepare(
        "SELECT (SELECT count(*) FROM tracks t JOIN files f ON f.id=t.file_id WHERE f.root_id=?1),"
        "(SELECT coalesce(sum(s.play_count),0) FROM stats s JOIN files f ON f.id=s.file_id WHERE f.root_id=?1),"
        "(SELECT count(*) FROM stats s JOIN files f ON f.id=s.file_id WHERE f.root_id=?1 AND s.favorite=1)+"
        "(SELECT count(DISTINCT t.album_id) FROM stats s JOIN files f ON f.id=s.file_id JOIN tracks t ON t.file_id=s.file_id "
        "WHERE f.root_id=?1 AND s.album_favorite=1),"
        "(SELECT count(*) FROM playlist_items i JOIN files f ON f.id=i.file_id WHERE f.root_id=?1)");
    row.bind(1, root).step();
    return {row.integer(0), row.integer(1), row.integer(2), row.integer(3)};
}

void hideDuplicates(LibraryStore& store, int64_t keep, const std::vector<int64_t>& hide) {
    store
        .write([&](sqlite::Database& db) {
            auto path = db.prepare("SELECT f.path FROM tracks t JOIN files f ON f.id=t.file_id WHERE t.id=?");
            if (!path.bind(1, keep).step()) throw std::invalid_argument("unknown track to keep");
            const auto kept = path.text(0);
            db.prepare("DELETE FROM hidden_duplicates WHERE path=?").bind(1, kept).run();
            auto add = db.prepare("INSERT OR REPLACE INTO hidden_duplicates(path,kept) VALUES(?,?)");
            for (const auto track : hide) {
                if (track == keep) continue;
                path.reset();
                if (!path.bind(1, track).step()) continue;
                const auto hidden = path.text(0);
                path.reset();
                add.reset();
                add.bind(1, hidden).bind(2, kept).run();
            }
            db.exec("UPDATE library_revision SET value=value+1 WHERE id=1");
        })
        .get();
}

void showDuplicates(LibraryStore& store, const std::vector<int64_t>& tracks) {
    store
        .write([&](sqlite::Database& db) {
            auto remove = db.prepare("DELETE FROM hidden_duplicates WHERE path=(SELECT f.path FROM tracks t JOIN files f ON "
                                     "f.id=t.file_id WHERE t.id=?)");
            for (const auto track : tracks) {
                remove.reset();
                remove.bind(1, track).run();
            }
            db.exec("UPDATE library_revision SET value=value+1 WHERE id=1");
        })
        .get();
}

LibraryHealth libraryHealth(const LibraryStore& store, int64_t limit, const CancellationToken& token) {
    Query q(store, std::nullopt, token);
    LibraryHealth health;
    health.revision = q.revision;
    auto folder = folderNames(q.db);
    const auto albums = [&](const std::string& condition, std::vector<LibraryAlbumInFolder>& out) {
        auto rows = q.db.prepare(std::string("SELECT ") + kAlbumColumns + kDuration + kAlbumFavorite + albumsFrom(condition) +
                                 " GROUP BY a.id ORDER BY a.sort_key,a.id");
        while (rows.step()) out.push_back(inFolder(folder, album(rows)));
    };

    const std::string noCover = " AND a.cover_id IS NULL";
    health.noCoverCount = q.db.scalar("SELECT COUNT(DISTINCT a.id)" + albumsFrom(noCover)).value_or(0);
    albums(noCover + " AND a.id IN (SELECT a.id" + albumsFrom(noCover) + " GROUP BY a.id ORDER BY a.sort_key,a.id LIMIT " +
               std::to_string(limit) + ")",
           health.noCover);

    const std::string untagged = " AND (trim(coalesce(t.title,''))='' OR trim(coalesce(t.artist,''))='' OR "
                                 "trim(coalesce(t.album,''))='')";
    health.untaggedCount =
        q.db.scalar(std::string("SELECT COUNT(*) FROM tracks t") + kJoins + "WHERE" + kVisible + untagged).value_or(0);
    {
        auto rows = q.db.prepare(std::string("SELECT ") + kTrackColumns + kDuration +
                                 ",coalesce(t.album_id,0),trim(coalesce(t.title,''))='',trim(coalesce(t.artist,''))='',"
                                 "trim(coalesce(t.album,''))='' FROM tracks t" +
                                 kJoins + kStats + "WHERE" + kVisible + untagged + " ORDER BY f.path LIMIT ?");
        rows.bind(1, limit);
        while (rows.step())
            health.untagged.push_back(
                {trackRow(rows), rows.integer(13), rows.integer(14) != 0, rows.integer(15) != 0, rows.integer(16) != 0});
    }

    std::vector<std::pair<int64_t, LibraryNumbering>> gaps;
    {
        auto rows = q.db.prepare(std::string("SELECT t.album_id,coalesce(t.disc_set,nullif(t.disc_number,0),1)+t.disc_shift,"
                                             "t.track_number FROM tracks t") +
                                 kJoins + "WHERE" + kVisible + " AND t.album_id IS NOT NULL AND coalesce(t.track_number,0)>0 " +
                                 "ORDER BY t.album_id,2,3");
        int64_t albumId = 0, disc = 0, last = 0;
        bool repeatedLast = false;
        LibraryNumbering current;
        const auto flush = [&] {
            if (albumId && (!current.missing.empty() || !current.repeated.empty()))
                gaps.emplace_back(albumId, std::move(current));
            current = {};
        };
        while (rows.step()) {
            const auto a = rows.integer(0), d = rows.integer(1), n = rows.integer(2);
            if (a != albumId) {
                flush();
                albumId = a;
                disc = 0;
                last = 0;
            }
            if (d != disc) {
                disc = d;
                if (n <= last) last = 0;
                repeatedLast = false;
            }
            if (n == last) {
                if (!repeatedLast) current.repeated.push_back({d, n});
                repeatedLast = true;
                continue;
            }
            for (int64_t missing = last + 1; missing < n && current.missing.size() < 100; ++missing)
                current.missing.push_back({d, missing});
            last = n;
            repeatedLast = false;
        }
        flush();
    }
    health.numberingCount = int64_t(gaps.size());
    if (std::cmp_greater(gaps.size(), limit)) gaps.resize(size_t(limit));
    if (!gaps.empty()) {
        std::string ids;
        for (const auto& [id, gap] : gaps) ids += (ids.empty() ? "" : ",") + std::to_string(id);
        std::vector<LibraryAlbumInFolder> rows;
        albums(" AND a.id IN (" + ids + ")", rows);
        std::unordered_map<int64_t, LibraryAlbumInFolder> byId;
        for (auto& a : rows) byId.emplace(a.album.id, std::move(a));
        for (auto& [id, gap] : gaps)
            if (const auto found = byId.find(id); found != byId.end()) {
                gap.album = found->second;
                health.numbering.push_back(std::move(gap));
            }
        std::ranges::sort(health.numbering, [](const LibraryNumbering& a, const LibraryNumbering& b) {
            return std::tie(a.album.album.title, a.album.album.id) < std::tie(b.album.album.title, b.album.album.id);
        });
    }

    const std::string unread = " AND f.kind='audio' AND NOT EXISTS(SELECT 1 FROM tracks t WHERE t.file_id=f.id) AND "
                               "NOT EXISTS(SELECT 1 FROM files c WHERE c.parent_id=f.id AND c.available=1)";
    const std::string damaged = " AND EXISTS(SELECT 1 FROM file_checks c WHERE c.file_id=f.id AND c.problem IS NOT NULL)";
    const auto fromFiles = std::string(" FROM files f JOIN roots r ON r.id=f.root_id WHERE") + kVisible;
    health.unreadableCount =
        q.db.scalar("SELECT COUNT(*)" + fromFiles + " AND ((1" + unread + ") OR (1" + damaged + "))").value_or(0);
    {
        auto rows = q.db.prepare("SELECT f.id,(SELECT c.problem FROM file_checks c WHERE c.file_id=f.id AND c.problem IS NOT "
                                 "NULL)" +
                                 fromFiles + " AND ((1" + unread + ") OR (1" + damaged + ")) ORDER BY f.path LIMIT ?");
        rows.bind(1, limit);
        while (rows.step())
            health.unreadable.push_back(
                {rows.integer(0), {}, rows.isNull(1) ? std::nullopt : std::optional(FileProblemKind(rows.integer(1)))});
    }
    {
        auto rows = q.db.prepare(
            std::string("SELECT ") + kTrackColumns + kDuration +
            ",coalesce(t.bits_per_sample,0),coalesce(t.sample_rate,0),f.size,coalesce(s.play_count,0)," + kHiddenDuplicate +
            ",f.content_hash,lower(trim(t.title)),"
            "lower(trim(t.artist)) FROM tracks t" +
            kJoins + kStats +
            "WHERE f.available=1 AND r.online=1 AND r.removed IS NULL AND trim(coalesce(t.title,''))<>'' AND "
            "trim(coalesce(t.artist,''))<>'' ORDER BY 20,21,13");
        struct Pending {
            LibraryDuplicateGroup group;
            std::vector<std::vector<uint8_t>> hashes;
            std::string title, artist;
            int64_t first = 0;
        } pending;
        std::vector<LibraryDuplicateGroup> open, done;
        const auto flush = [&] {
            if (pending.group.copies.size() > 1) {
                const auto& hashes = pending.hashes;
                pending.group.identical =
                    !hashes.front().empty() && std::ranges::all_of(hashes, [&](const auto& h) { return h == hashes.front(); });
                const bool resolved =
                    std::ranges::any_of(pending.group.copies, [](const LibraryDuplicate& c) { return c.hidden; });
                (resolved ? done : open).push_back(std::move(pending.group));
            }
            pending = {};
        };
        while (rows.step()) {
            LibraryDuplicate copy{trackRow(rows),   rows.integer(13), rows.integer(14),
                                  rows.integer(15), rows.integer(16), rows.integer(17) != 0};
            const auto title = rows.text(19), artist = rows.text(20);
            if (title != pending.title || artist != pending.artist || copy.track.durationMs - pending.first >= 1000) {
                flush();
                pending.title = title;
                pending.artist = artist;
                pending.first = copy.track.durationMs;
            }
            pending.hashes.push_back(rows.isNull(18) ? std::vector<uint8_t>{} : rows.blob(18));
            pending.group.copies.push_back(std::move(copy));
        }
        flush();
        health.duplicatesCount = int64_t(open.size());
        for (auto* groups : {&open, &done})
            for (auto& group : *groups)
                if (std::cmp_less(health.duplicates.size(), limit)) health.duplicates.push_back(std::move(group));
    }
    const auto onDisk = [&](int64_t file, const std::string& otherwise) {
        return utf8Of(audioFileOf(pathFromUtf8(libraryStoredPath(q.db, file).value_or(otherwise))));
    };
    for (auto& group : health.duplicates)
        for (auto& copy : group.copies) copy.track.path = onDisk(copy.track.track.file, copy.track.path);
    for (auto& file : health.unreadable) file.path = onDisk(file.file, {});
    for (auto& t : health.untagged) t.track.path = onDisk(t.track.track.file, t.track.path);
    return health;
}

} // namespace camel::server
