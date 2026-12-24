// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#include "Server/Library/LibraryBrowse.h"

#include <algorithm>
#include <stdexcept>
#include <sqlite3.h>
#include "Common/platform/Paths.h"
#include "Server/Library/LibraryText.h"

namespace camel::server {
namespace {

// Search plans (docs/Plan.md §12.1). One full-text pass collects up to kHits match ids; the tracks, albums and artists
// of a narrower query are then read from those ids. A broader query walks the sort order and tests each row's text,
// stopping once the page is full: "nig" in a 100k library matches 40k titles, 330 ms ordered against under 1 ms walked.
// With at least 2% of the rows matching, a walk to row kWalkRows reads about 10k rows; deeper pages order every match.
constexpr int64_t kHits = 2000, kWalkRows = 200;

constexpr const char* kVisibleTrack = " f.available=1 AND r.online=1 AND NOT EXISTS(SELECT 1 FROM hidden_duplicates h JOIN files "
                                      "k ON k.path=h.kept AND k.available=1 JOIN roots kr ON "
                                      "kr.id=k.root_id AND kr.online=1 AND kr.removed IS NULL WHERE h.path=f.path) ";
// What tracks_fts indexes, matched as the trigram phrase matches it: a substring of the normalized text in ?1.
constexpr const char* kTextMatch =
    " (instr(coalesce(t.title_norm,t.title,''),?1)>0 OR instr(coalesce(t.album_norm,t.album,''),?1)>0 "
    "OR instr(coalesce(t.artist_norm,t.artist,''),?1)>0) ";
constexpr const char* kTracks = " FROM tracks t JOIN files f ON f.id=t.file_id JOIN roots r ON r.id=f.root_id ";
constexpr const char* kFtsTracks = " FROM tracks_fts JOIN tracks t ON t.id=tracks_fts.rowid "
                                   "JOIN files f ON f.id=t.file_id JOIN roots r ON r.id=f.root_id ";
constexpr const char* kArtistFtsTracks = " FROM track_artists_fts JOIN tracks t ON t.id=track_artists_fts.rowid "
                                         "JOIN files f ON f.id=t.file_id JOIN roots r ON r.id=f.root_id ";
constexpr const char* kVisible = " f.available=1 AND r.online=1 AND NOT EXISTS(SELECT 1 FROM hidden_duplicates h JOIN files k ON "
                                 "k.path=h.kept AND k.available=1 JOIN roots kr ON "
                                 "kr.id=k.root_id AND kr.online=1 AND kr.removed IS NULL WHERE h.path=f.path) ";

// How well a normalized name matches the normalized query in ?4: all of it, its start, the start of a word, elsewhere.
// Results rank by it where every match is ordered anyway; a walk keeps the sort order, which ranking would have to read
// in full (15,882 matches of "the" take about 200 ms to rank against under 1 ms walked).
std::string rank(const std::string& name) {
    return "CASE WHEN " + name + "=?4 THEN 0 WHEN substr(" + name + ",1,length(?4))=?4 THEN 1 WHEN instr(" + name +
           ",' '||?4)>0 THEN 2 ELSE 3 END";
}

struct Search {
    enum class Plan { Browse, Like, Hits, Walk, Fts } plan = Plan::Browse;
    std::string text;    // normalized query, matched by instr in Walk
    std::string phrase;  // FTS5 phrase for Fts
    std::string pattern; // LIKE pattern for one or two characters
    std::string hits;    // JSON array of matching track ids for Hits, and for Like when there are few

    // The few tracks a short query matches, in ?5, which Like's filters are kept to.
    std::string likeHits() const {
        return plan == Plan::Like && !hits.empty() ? " AND t.id IN (SELECT value FROM json_each(?5)) " : "";
    }

    // The filter and its first bound parameter: ?1 for every plan.
    std::string filter() const {
        switch (plan) {
        case Plan::Browse:
            return {};
        case Plan::Like:
            return " AND (t.title_norm LIKE ?1 ESCAPE '\\' OR t.artist_norm LIKE ?1 ESCAPE '\\' OR t.album_norm LIKE ?1 "
                   "ESCAPE '\\') " +
                   likeHits();
        case Plan::Hits:
            return " AND t.id IN (SELECT value FROM json_each(?1)) ";
        case Plan::Walk:
            return std::string(" AND") + kTextMatch;
        case Plan::Fts:
            return " AND tracks_fts MATCH ?1 ";
        }
        return {};
    }
    const char* from() const { return plan == Plan::Fts ? kFtsTracks : kTracks; }
    void bind(sqlite::Statement& statement) const {
        switch (plan) {
        case Plan::Browse:
            break;
        case Plan::Like:
            statement.bind(1, pattern);
            if (!hits.empty()) statement.bind(5, hits);
            break;
        case Plan::Hits:
            statement.bind(1, hits);
            break;
        case Plan::Walk:
            statement.bind(1, text);
            break;
        case Plan::Fts:
            statement.bind(1, phrase);
            break;
        }
    }
    // Exact totals of a walked query need every match, which only the full-text index lists cheaply.
    Search counting() const {
        Search all = *this;
        if (plan == Plan::Walk) all.plan = Plan::Fts;
        return all;
    }
};

Search plan(sqlite::Database& db, std::string_view filter, int64_t offset, int64_t limit) {
    Search search;
    if (filter.empty()) return search;
    search.text = filter;
    const auto characters = std::count_if(filter.begin(), filter.end(), [](unsigned char c) { return (c & 0xc0) != 0x80; });
    if (characters < 3) {
        search.plan = Search::Plan::Like;
        search.pattern = "%";
        for (char c : filter) {
            if (c == '%' || c == '_' || c == '\\') search.pattern.push_back('\\');
            search.pattern.push_back(c);
        }
        search.pattern.push_back('%');
        // The few tracks such a query matches are looked up among the tracks' Han, kana and Hangul characters and pairs,
        // or found in one pass over the names' own index; the page, the albums and the artists then read those alone
        // rather than every track each.
        const bool pairs = hasCjkCharacter(filter);
        auto rows = db.prepare(pairs ? "SELECT track_id FROM track_pairs WHERE gram=?1 LIMIT ?2"
                                     : "SELECT id FROM tracks INDEXED BY tracks_search_text WHERE title_norm LIKE ?1 "
                                       "ESCAPE '\\' OR artist_norm LIKE ?1 ESCAPE '\\' OR album_norm LIKE ?1 ESCAPE '\\' "
                                       "LIMIT ?2");
        rows.bind(1, pairs ? filter : std::string_view(search.pattern)).bind(2, kHits + 1);
        std::string hits = "[";
        int64_t count = 0;
        while (rows.step()) {
            if (count++) hits.push_back(',');
            hits += std::to_string(rows.integer(0));
        }
        if (count <= kHits) search.hits = hits + "]";
        return search;
    }
    search.phrase = "\"";
    for (char c : filter) {
        search.phrase.push_back(c);
        if (c == '\"') search.phrase.push_back(c);
    }
    search.phrase.push_back('\"');
    auto rows = db.prepare("SELECT rowid FROM tracks_fts WHERE tracks_fts MATCH ? LIMIT ?");
    rows.bind(1, search.phrase).bind(2, kHits + 1);
    int64_t count = 0;
    search.hits = "[";
    while (rows.step()) {
        if (count++) search.hits.push_back(',');
        search.hits += std::to_string(rows.integer(0));
    }
    search.hits.push_back(']');
    search.plan = count <= kHits ? Search::Plan::Hits : offset + limit <= kWalkRows ? Search::Plan::Walk : Search::Plan::Fts;
    return search;
}

void cancellable(sqlite::Database& db, const CancellationToken& token) {
    sqlite3_progress_handler(
        db.handle(), 1000, [](void* context) { return static_cast<const CancellationToken*>(context)->cancelled() ? 1 : 0; },
        const_cast<CancellationToken*>(&token));
}

LibraryTrackPage tracks(sqlite::Database& db, const Search& search, int64_t offset, int64_t limit, bool totals,
                        const CancellationToken& token) {
    LibraryTrackPage result;
    const bool walk = search.plan == Search::Plan::Walk;
    // A search counts its matches while ordering them; browsing and walking count separately.
    const bool windowTotal = totals && !walk && search.plan != Search::Plan::Browse;
    const std::string columns =
        std::string("SELECT t.id,coalesce(t.title,''),coalesce(t.artist,''),coalesce(t.album,''),"
                    "f.path,t.file_id,CASE WHEN t.sample_rate>0 THEN "
                    "(coalesce(t.end_frame,t.total_frames,0)-t.start_frame)*1000/t.sample_rate ELSE 0 END,coalesce(f.name,'')") +
        (windowTotal ? ",count(*) OVER()" : "");
    const std::string select = walk ? columns +
                                          " FROM tracks t INDEXED BY tracks_title_sort JOIN files f ON f.id=t.file_id "
                                          "JOIN roots r ON r.id=f.root_id WHERE" +
                                          kTextMatch + "AND" + kVisibleTrack
                                    : columns + search.from() + " WHERE" + kVisible + search.filter();
    // Up to kHits matches rank by title; broader queries walk or page in title order.
    const bool ranked = search.plan == Search::Plan::Hits;
    auto rows =
        db.prepare(select + " ORDER BY " + (ranked ? rank("t.title_norm") + "," : "") + "t.title_sort,t.id LIMIT ?2 OFFSET ?3");
    search.bind(rows);
    rows.bind(2, limit).bind(3, offset);
    if (ranked) rows.bind(4, search.text);
    bool hasRow = rows.step();
    if (hasRow && windowTotal) result.total = rows.integer(8);
    if (totals && !(hasRow && windowTotal)) {
        const auto all = search.counting();
        auto count = db.prepare(std::string("SELECT count(*)") + all.from() + " WHERE" + kVisible + all.filter());
        all.bind(count);
        if (count.step()) result.total = count.integer(0);
    }
    for (; hasRow; hasRow = rows.step()) {
        if (token.cancelled()) throw std::runtime_error("library query cancelled");
        const auto title = rows.text(1).empty() ? utf8Of(pathFromUtf8(rows.text(7)).stem()) : rows.text(1);
        result.tracks.push_back(
            {rows.integer(0), title, rows.text(2), rows.text(3), rows.text(4), rows.integer(5), rows.integer(6)});
    }
    return result;
}

LibraryTrackPage page(const LibraryStore& store, std::string_view filter, int64_t offset, int64_t limit,
                      std::optional<uint64_t> expectedRevision, const CancellationToken& token) {
    if (offset < 0 || limit < 1 || limit > 500) throw std::invalid_argument("invalid library page range");
    if (token.cancelled()) throw std::runtime_error("library query cancelled");
    auto db = store.openReader();
    cancellable(db, token);
    db.exec("BEGIN");
    const auto revision = uint64_t(db.scalar("SELECT value FROM library_revision WHERE id=1").value_or(0));
    if (expectedRevision && *expectedRevision != revision) throw LibraryRevisionChanged();
    auto result = tracks(db, plan(db, filter, offset, limit), offset, limit, true, token);
    result.revision = revision;
    if (token.cancelled()) throw std::runtime_error("library query cancelled");
    db.exec("COMMIT");
    return result;
}

} // namespace

LibraryTrackPage browseTracks(const LibraryStore& store, int64_t offset, int64_t limit, std::optional<uint64_t> expectedRevision,
                              const CancellationToken& token) {
    return page(store, {}, offset, limit, expectedRevision, token);
}

LibraryTrackPage searchTracks(const LibraryStore& store, const std::string& query, int64_t offset, int64_t limit,
                              std::optional<uint64_t> expectedRevision, const CancellationToken& token) {
    return page(store, normalizeLibrarySearch(query), offset, limit, expectedRevision, token);
}

LibrarySearchResults searchLibrary(const LibraryStore& store, const std::string& query, int64_t offset, int64_t limit,
                                   std::optional<uint64_t> expectedRevision, const CancellationToken& token, bool totals) {
    if (offset < 0 || limit < 1 || limit > 500) throw std::invalid_argument("invalid library page range");
    if (token.cancelled()) throw std::runtime_error("library query cancelled");
    auto result = LibrarySearchResults{};
    const auto normalized = normalizeLibrarySearch(query);
    auto db = store.openReader();
    cancellable(db, token);
    db.exec("BEGIN");
    result.revision = uint64_t(db.scalar("SELECT value FROM library_revision WHERE id=1").value_or(0));
    if (expectedRevision && *expectedRevision != result.revision) throw LibraryRevisionChanged();
    const auto search = plan(db, normalized, offset, limit);
    result.tracks = tracks(db, search, offset, limit, totals, token);
    result.tracks.revision = result.revision;
    if (normalized.empty()) return result;

    // Albums with a matching visible track; a walk tests each album's tracks in album order.
    {
        const bool like = search.plan == Search::Plan::Like;
        const std::string albumFilter =
            like ? " AND (t.album_norm LIKE ?1 ESCAPE '\\' OR t.artist_norm LIKE ?1 ESCAPE '\\') " + search.likeHits()
                 : search.filter();
        const std::string albumFrom = std::string(search.from()) + "JOIN albums a ON a.id=t.album_id ";
        // Albums of a broad query keep the order their walk reads them in, on every page.
        const bool ranked = like || search.plan == Search::Plan::Hits;
        auto rows = db.prepare(
            search.plan == Search::Plan::Walk
                ? std::string("SELECT a.id,coalesce(a.title,''),coalesce(a.album_artist,'') FROM albums a INDEXED BY "
                              "albums_sort WHERE EXISTS (SELECT 1 FROM tracks t JOIN files f ON f.id=t.file_id "
                              "JOIN roots r ON r.id=f.root_id WHERE t.album_id=a.id AND") +
                      kTextMatch + "AND" + kVisibleTrack + ") ORDER BY a.sort_key,a.id LIMIT ?2 OFFSET ?3"
                : "SELECT id,title,artist FROM (SELECT a.id,coalesce(a.title,'') title,coalesce(a.album_artist,'') artist,"
                  "a.sort_key," +
                      (ranked ? rank("a.title_norm") : std::string("0")) + " rank" + albumFrom + "WHERE" + kVisible +
                      albumFilter +
                      " GROUP BY a.id) "
                      "ORDER BY rank,sort_key,id LIMIT ?2 OFFSET ?3");
        search.bind(rows);
        rows.bind(2, limit).bind(3, offset);
        if (ranked) rows.bind(4, search.text);
        while (rows.step()) result.albums.push_back({rows.integer(0), rows.text(1), rows.text(2)});
        if (totals) {
            const auto all = search.counting();
            const std::string allFilter = like ? albumFilter : all.filter();
            auto total = db.prepare(std::string("SELECT COUNT(DISTINCT a.id)") + all.from() +
                                    "JOIN albums a ON a.id=t.album_id WHERE" + kVisible + allFilter);
            all.bind(total);
            if (total.step()) result.totalAlbums = total.integer(0);
        }
    }

    // Artists whose name matches: a multi-artist track lists each of its artists whose own name holds the query.
    {
        const std::string artist = "coalesce(nullif(v.value,''),t.artist,'')";
        Search named = search;
        const char* artistTracks = named.from();
        std::string artistFilter;
        switch (search.plan) {
        case Search::Plan::Like:
            artistFilter = " AND (t.artist_norm LIKE ?1 ESCAPE '\\' OR v.value_norm LIKE ?1 ESCAPE '\\') " + search.likeHits();
            break;
        case Search::Plan::Hits:
            artistFilter = search.filter() + " AND instr(coalesce(t.artist_norm,t.artist,''),?4)>0 ";
            break;
        default:
            // The artists' own index: the tracks' index would read every title holding the word to find the few artists.
            named.plan = Search::Plan::Fts;
            artistTracks = kArtistFtsTracks;
            artistFilter = " AND track_artists_fts MATCH ?1 ";
        }
        // The track's credit matched; of its names, those that hold the query.
        artistFilter += " AND instr(coalesce(v.value_norm,t.artist_norm,''),?4)>0 ";
        const std::string artistFrom =
            std::string(artistTracks) + "LEFT JOIN track_values v ON v.track_id=t.id AND v.field='artist' ";
        // Every matching artist is grouped anyway, so artists always rank.
        auto rows =
            db.prepare("SELECT name FROM (SELECT " + artist + " name,min(coalesce(v.sort_key,t.artist_sort)) sort_key," + "min(" +
                       rank("coalesce(v.value_norm,t.artist_norm)") + ") rank" + artistFrom + "WHERE" + kVisible + artistFilter +
                       " GROUP BY " + artist + ") ORDER BY rank,sort_key,name LIMIT ?2 OFFSET ?3");
        named.bind(rows);
        rows.bind(2, limit).bind(3, offset).bind(4, search.text);
        while (rows.step()) result.artists.push_back(rows.text(0));
        if (totals) {
            auto total = db.prepare("SELECT COUNT(DISTINCT " + artist + ")" + artistFrom + "WHERE" + kVisible + artistFilter);
            named.bind(total);
            total.bind(4, search.text);
            if (total.step()) result.totalArtists = total.integer(0);
        }
    }
    if (token.cancelled()) throw std::runtime_error("library query cancelled");
    db.exec("COMMIT");
    return result;
}

} // namespace camel::server
