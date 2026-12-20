// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Library/LibrarySchema.h"

#include <format>
#include <stdexcept>
#include <string>
#include <utility>

namespace camel::server {
namespace {

// Identities: files.id is the file identity (kept across verified moves, docs/Plan.md §7.2); a track was
// (file_id, cue_index) until schema v12 and is its file since; queue entries have their own entry_id. Statistics and
// ratings are keyed by the track identity, not by tracks.id, so they outlive a track row that a rescan replaces.
constexpr const char* kSchemaV1 = R"sql(
CREATE TABLE roots (
    id INTEGER PRIMARY KEY,
    path TEXT NOT NULL UNIQUE,
    online INTEGER NOT NULL DEFAULT 1,
    last_scan INTEGER,
    added INTEGER NOT NULL,
    removed INTEGER
);

CREATE TABLE folders (
    id INTEGER PRIMARY KEY,
    root_id INTEGER NOT NULL REFERENCES roots(id),
    parent_id INTEGER REFERENCES folders(id),
    path TEXT NOT NULL UNIQUE,
    mtime INTEGER
);

CREATE TABLE files (
    id INTEGER PRIMARY KEY,
    folder_id INTEGER REFERENCES folders(id),
    root_id INTEGER REFERENCES roots(id),
    path TEXT NOT NULL,
    kind TEXT NOT NULL CHECK (kind IN ('audio', 'cue', 'image', 'lrc')),
    size INTEGER NOT NULL,
    mtime INTEGER NOT NULL,
    volume_serial INTEGER,
    file_index BLOB,
    content_hash BLOB,
    available INTEGER NOT NULL DEFAULT 1,
    last_seen INTEGER
);
CREATE UNIQUE INDEX files_available_path ON files(path) WHERE available = 1;
CREATE INDEX files_volume_index ON files(volume_serial, file_index);
CREATE INDEX files_folder ON files(folder_id);

CREATE TABLE covers (
    id INTEGER PRIMARY KEY,
    source TEXT NOT NULL,
    file_id INTEGER REFERENCES files(id),
    digest BLOB,
    mime TEXT,
    width INTEGER,
    height INTEGER,
    cache_path TEXT
);

CREATE TABLE albums (
    id INTEGER PRIMARY KEY,
    folder_id INTEGER REFERENCES folders(id),
    grouping_key TEXT NOT NULL UNIQUE,
    title TEXT NOT NULL,
    album_artist TEXT,
    year INTEGER,
    disc_count INTEGER,
    cover_id INTEGER REFERENCES covers(id),
    added INTEGER NOT NULL,
    title_norm TEXT,
    artist_norm TEXT,
    sort_key BLOB
);

CREATE TABLE tracks (
    id INTEGER PRIMARY KEY,
    file_id INTEGER NOT NULL REFERENCES files(id),
    cue_index INTEGER NOT NULL DEFAULT 0,
    cue_file_id INTEGER REFERENCES files(id),
    start_frame INTEGER NOT NULL DEFAULT 0,
    end_frame INTEGER,
    album_id INTEGER REFERENCES albums(id),
    title TEXT,
    album TEXT,
    album_artist TEXT,
    artist TEXT,
    composer TEXT,
    genre TEXT,
    year INTEGER,
    track_number INTEGER,
    track_total INTEGER,
    disc_number INTEGER,
    disc_total INTEGER,
    format TEXT,
    sample_rate INTEGER,
    bits_per_sample INTEGER,
    channels INTEGER,
    total_frames INTEGER,
    rg_track_gain REAL,
    rg_track_peak REAL,
    rg_album_gain REAL,
    rg_album_peak REAL,
    rg_analysis_gain REAL,
    rg_analysis_peak REAL,
    embedded_cover INTEGER NOT NULL DEFAULT 0,
    lyrics TEXT NOT NULL DEFAULT 'none' CHECK (lyrics IN ('none', 'embedded', 'lrc')),
    title_norm TEXT,
    album_norm TEXT,
    artist_norm TEXT,
    title_sort BLOB,
    album_sort BLOB,
    artist_sort BLOB,
    UNIQUE (file_id, cue_index)
);
CREATE INDEX tracks_album ON tracks(album_id);

CREATE TABLE track_values (
    track_id INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,
    field TEXT NOT NULL CHECK (field IN ('artist', 'composer', 'genre')),
    position INTEGER NOT NULL,
    value TEXT NOT NULL,
    value_norm TEXT,
    sort_key BLOB,
    PRIMARY KEY (track_id, field, position)
);
CREATE INDEX track_values_lookup ON track_values(field, value_norm);

CREATE TABLE playlists (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL,
    created INTEGER NOT NULL,
    modified INTEGER NOT NULL
);

CREATE TABLE playlist_items (
    playlist_id INTEGER NOT NULL REFERENCES playlists(id) ON DELETE CASCADE,
    position INTEGER NOT NULL,
    file_id INTEGER REFERENCES files(id),
    cue_index INTEGER NOT NULL DEFAULT 0,
    source_description TEXT NOT NULL,
    PRIMARY KEY (playlist_id, position)
);

CREATE TABLE queue (
    position INTEGER PRIMARY KEY,
    entry_id INTEGER NOT NULL UNIQUE,
    file_id INTEGER REFERENCES files(id),
    cue_index INTEGER NOT NULL DEFAULT 0,
    path TEXT NOT NULL,
    start_frame INTEGER NOT NULL DEFAULT 0,
    end_frame INTEGER,
    decoder TEXT,
    source_description TEXT NOT NULL
);

CREATE TABLE app_state (
    key TEXT PRIMARY KEY,
    value TEXT NOT NULL
);

CREATE TABLE stats (
    file_id INTEGER NOT NULL REFERENCES files(id),
    cue_index INTEGER NOT NULL DEFAULT 0,
    play_count INTEGER NOT NULL DEFAULT 0,
    last_played INTEGER,
    rating INTEGER CHECK (rating BETWEEN 1 AND 5),
    favorite INTEGER NOT NULL DEFAULT 0,
    detached INTEGER,
    PRIMARY KEY (file_id, cue_index)
);

CREATE TABLE change_log (
    id INTEGER PRIMARY KEY,
    time INTEGER NOT NULL,
    action TEXT NOT NULL,
    old_path TEXT,
    new_path TEXT,
    before_json TEXT,
    after_json TEXT,
    undo_state TEXT NOT NULL DEFAULT 'none',
    journal_ref TEXT NOT NULL
);

CREATE VIRTUAL TABLE tracks_fts USING fts5(
    title_norm, album_norm, artist_norm,
    content = 'tracks', content_rowid = 'id', tokenize = 'trigram'
);
)sql";

} // namespace

const std::vector<Migration>& libraryMigrations() {
    static const std::vector<Migration> migrations = {
        [](sqlite::Database& db) { db.exec(kSchemaV1); },
        [](sqlite::Database& db) {
            // Identity state: established (0), awaiting a complete scan (1), superseded provisional record (2).
            db.exec("ALTER TABLE files ADD COLUMN created INTEGER NOT NULL DEFAULT 0;"
                    "ALTER TABLE files ADD COLUMN volume_key TEXT;"
                    "ALTER TABLE files ADD COLUMN identity_state INTEGER NOT NULL DEFAULT 0;"
                    "CREATE INDEX files_trusted_identity ON files(volume_key,file_index,created);"
                    "CREATE INDEX files_content_hash ON files(content_hash) WHERE content_hash IS NOT NULL;"
                    "CREATE INDEX files_unfingerprinted_size ON files(kind,size) "
                    "WHERE content_hash IS NULL AND identity_state<>2;");
        },
        [](sqlite::Database& db) {
            db.exec("ALTER TABLE tracks ADD COLUMN cue_pregap_75ths INTEGER NOT NULL DEFAULT 0;"
                    "ALTER TABLE tracks ADD COLUMN cue_postgap_75ths INTEGER NOT NULL DEFAULT 0;"
                    "CREATE VIEW library_tracks AS SELECT t.* FROM tracks t WHERE t.cue_index>0 OR "
                    "(t.cue_index=0 AND NOT EXISTS(SELECT 1 FROM tracks v WHERE v.file_id=t.file_id AND v.cue_index<>0));");
        },
        [](sqlite::Database& db) {
            db.exec("ALTER TABLE tracks ADD COLUMN title_sort_tag TEXT;"
                    "ALTER TABLE tracks ADD COLUMN album_sort_tag TEXT;"
                    "ALTER TABLE tracks ADD COLUMN artist_sort_tag TEXT;"
                    "ALTER TABLE track_values ADD COLUMN sort_source TEXT;"
                    "CREATE INDEX tracks_title_sort ON tracks(title_sort,id);"
                    "CREATE INDEX tracks_artist_sort ON tracks(artist_sort,id);"
                    "CREATE INDEX tracks_album_sort ON tracks(album_sort,id);"
                    "CREATE INDEX albums_sort ON albums(sort_key,id);"
                    "CREATE INDEX track_values_sort ON track_values(field,sort_key);"
                    "UPDATE tracks SET title_norm=coalesce(title_norm,title,''),album_norm=coalesce(album_norm,album,''),"
                    "artist_norm=coalesce(artist_norm,artist,'');"
                    "CREATE TABLE library_revision (id INTEGER PRIMARY KEY CHECK(id=1), value INTEGER NOT NULL);"
                    "INSERT INTO library_revision VALUES(1,0);"
                    "CREATE TRIGGER tracks_revision_insert AFTER INSERT ON tracks BEGIN UPDATE library_revision SET "
                    "value=value+1 WHERE id=1; END;"
                    "CREATE TRIGGER tracks_revision_update AFTER UPDATE ON tracks BEGIN UPDATE library_revision SET "
                    "value=value+1 WHERE id=1; END;"
                    "CREATE TRIGGER tracks_revision_delete AFTER DELETE ON tracks BEGIN UPDATE library_revision SET "
                    "value=value+1 WHERE id=1; END;"
                    "CREATE TRIGGER files_revision_update AFTER UPDATE OF available ON files BEGIN UPDATE library_revision SET "
                    "value=value+1 WHERE id=1; END;"
                    "CREATE TRIGGER roots_revision_update AFTER UPDATE OF online ON roots BEGIN UPDATE library_revision SET "
                    "value=value+1 WHERE id=1; END;"
                    "CREATE TRIGGER tracks_fts_insert AFTER INSERT ON tracks BEGIN INSERT INTO "
                    "tracks_fts(rowid,title_norm,album_norm,artist_norm) "
                    "VALUES(new.id,coalesce(new.title_norm,new.title,''),coalesce(new.album_norm,new.album,''),coalesce(new."
                    "artist_norm,new.artist,'')); END;"
                    "CREATE TRIGGER tracks_fts_update AFTER UPDATE ON tracks "
                    "WHEN old.title IS NOT new.title OR old.album IS NOT new.album OR old.artist IS NOT new.artist "
                    "OR old.title_norm IS NOT new.title_norm OR old.album_norm IS NOT new.album_norm OR old.artist_norm IS NOT "
                    "new.artist_norm "
                    "BEGIN INSERT INTO tracks_fts(tracks_fts,rowid,title_norm,album_norm,artist_norm) "
                    "VALUES('delete',old.id,coalesce(old.title_norm,old.title,''),coalesce(old.album_norm,old.album,''),coalesce("
                    "old.artist_norm,old.artist,''));"
                    "INSERT INTO tracks_fts(rowid,title_norm,album_norm,artist_norm) "
                    "VALUES(new.id,coalesce(new.title_norm,new.title,''),"
                    "coalesce(new.album_norm,new.album,''),coalesce(new.artist_norm,new.artist,'')); END;"
                    "CREATE TRIGGER tracks_fts_delete AFTER DELETE ON tracks BEGIN INSERT INTO "
                    "tracks_fts(tracks_fts,rowid,title_norm,album_norm,artist_norm) "
                    "VALUES('delete',old.id,coalesce(old.title_norm,old.title,''),coalesce(old.album_norm,old.album,''),coalesce("
                    "old.artist_norm,old.artist,'')); END;"
                    "INSERT INTO tracks_fts(tracks_fts) VALUES('rebuild');");
        },
        [](sqlite::Database& db) {
            // An estimated total_frames is replaced by the exact length the first time playback opens the file.
            db.exec("ALTER TABLE tracks ADD COLUMN length_estimated INTEGER NOT NULL DEFAULT 0;");
        },
        [](sqlite::Database& db) {
            // One row per play session (started: UTC ms; utc_offset: local minutes east of UTC); kept permanently.
            db.exec("ALTER TABLE stats ADD COLUMN listened_ms INTEGER NOT NULL DEFAULT 0;"
                    "CREATE TABLE play_events (id INTEGER PRIMARY KEY, file_id INTEGER NOT NULL REFERENCES files(id),"
                    "cue_index INTEGER NOT NULL DEFAULT 0, started INTEGER NOT NULL, utc_offset INTEGER NOT NULL,"
                    "heard_ms INTEGER NOT NULL, counted INTEGER NOT NULL DEFAULT 0);"
                    "CREATE INDEX play_events_started ON play_events(started);"
                    "CREATE INDEX play_events_track ON play_events(file_id,cue_index);");
        },
        [](sqlite::Database& db) {
            // Items get stable ids for quick Undo and an added time for sorting; positions are renumbered on edits.
            db.exec("ALTER TABLE playlists ADD COLUMN revision INTEGER NOT NULL DEFAULT 0;"
                    "CREATE UNIQUE INDEX playlists_name ON playlists(name);"
                    "CREATE TABLE playlist_items_v7 (id INTEGER PRIMARY KEY,"
                    "playlist_id INTEGER NOT NULL REFERENCES playlists(id) ON DELETE CASCADE,"
                    "position INTEGER NOT NULL, file_id INTEGER REFERENCES files(id), cue_index INTEGER NOT NULL DEFAULT 0,"
                    "source_description TEXT NOT NULL, added INTEGER NOT NULL DEFAULT 0);"
                    "INSERT INTO playlist_items_v7(playlist_id,position,file_id,cue_index,source_description) "
                    "SELECT playlist_id,position,file_id,cue_index,source_description FROM playlist_items;"
                    "DROP TABLE playlist_items;"
                    "ALTER TABLE playlist_items_v7 RENAME TO playlist_items;"
                    "CREATE INDEX playlist_items_order ON playlist_items(playlist_id,position);"
                    "CREATE INDEX playlist_items_track ON playlist_items(file_id,cue_index);");
        },
        [](sqlite::Database& db) {
            // Compact YYYYMMDD dates were stored whole as the year.
            db.exec("UPDATE tracks SET year=CAST(substr(year,1,4) AS INTEGER) WHERE year>9999;"
                    "UPDATE albums SET year=CAST(substr(year,1,4) AS INTEGER) WHERE year>9999;");
        },
        [](sqlite::Database& db) {
            // Paths are lowercase keys; the on-disk names and a root's display path and location are kept so browsing
            // never reads the music storage (docs/Plan.md §7). Scans fill them in.
            db.exec("ALTER TABLE folders ADD COLUMN name TEXT;"
                    "ALTER TABLE files ADD COLUMN name TEXT;"
                    "ALTER TABLE roots ADD COLUMN display TEXT;"
                    "ALTER TABLE roots ADD COLUMN location TEXT;");
        },
        [](sqlite::Database& db) {
            // Whether an audio file carries a CUESHEET block, so rebuilding CUE tracks reads only the files that do.
            db.exec("ALTER TABLE files ADD COLUMN embedded_cue INTEGER;");
        },
        [](sqlite::Database& db) {
            // CUE sheets are no longer supported: their tracks go, each file shows as one track again, and the next scan
            // regroups the albums.
            db.exec("DELETE FROM track_values WHERE track_id IN (SELECT id FROM tracks WHERE cue_index<>0);"
                    "DELETE FROM tracks WHERE cue_index<>0;"
                    "UPDATE files SET available=0 WHERE kind='cue';"
                    "DELETE FROM app_state WHERE key LIKE 'cue_encoding:%';"
                    "INSERT OR REPLACE INTO app_state(key,value) SELECT 'library_derived_dirty:'||id,1 FROM roots;"
                    "ALTER TABLE files DROP COLUMN embedded_cue;");
        },
        [](sqlite::Database& db) {
            // A track is identified by its file: the CUE index, CUE file and gap columns and the view hiding CUE
            // duplicates go. Tables keyed by the index are rebuilt with their rows, ids and full-text entries intact.
            std::vector<std::string> tracksIndexesAndTriggers;
            auto existing = db.prepare("SELECT sql FROM sqlite_master WHERE tbl_name='tracks' AND type IN ('index','trigger') "
                                       "AND sql IS NOT NULL");
            while (existing.step()) tracksIndexesAndTriggers.push_back(existing.text(0));
            constexpr const char* kColumns =
                "id,file_id,start_frame,end_frame,album_id,title,album,album_artist,artist,composer,genre,year,track_number,"
                "track_total,disc_number,disc_total,format,sample_rate,bits_per_sample,channels,total_frames,rg_track_gain,"
                "rg_track_peak,rg_album_gain,rg_album_peak,rg_analysis_gain,rg_analysis_peak,embedded_cover,lyrics,title_norm,"
                "album_norm,artist_norm,title_sort,album_sort,artist_sort,title_sort_tag,album_sort_tag,artist_sort_tag,"
                "length_estimated";
            db.exec(std::string(R"sql(
DROP VIEW library_tracks;
CREATE TABLE tracks_v12 (
    id INTEGER PRIMARY KEY,
    file_id INTEGER NOT NULL UNIQUE REFERENCES files(id),
    start_frame INTEGER NOT NULL DEFAULT 0,
    end_frame INTEGER,
    album_id INTEGER REFERENCES albums(id),
    title TEXT,
    album TEXT,
    album_artist TEXT,
    artist TEXT,
    composer TEXT,
    genre TEXT,
    year INTEGER,
    track_number INTEGER,
    track_total INTEGER,
    disc_number INTEGER,
    disc_total INTEGER,
    format TEXT,
    sample_rate INTEGER,
    bits_per_sample INTEGER,
    channels INTEGER,
    total_frames INTEGER,
    rg_track_gain REAL,
    rg_track_peak REAL,
    rg_album_gain REAL,
    rg_album_peak REAL,
    rg_analysis_gain REAL,
    rg_analysis_peak REAL,
    embedded_cover INTEGER NOT NULL DEFAULT 0,
    lyrics TEXT NOT NULL DEFAULT 'none' CHECK (lyrics IN ('none', 'embedded', 'lrc')),
    title_norm TEXT,
    album_norm TEXT,
    artist_norm TEXT,
    title_sort BLOB,
    album_sort BLOB,
    artist_sort BLOB,
    title_sort_tag TEXT,
    album_sort_tag TEXT,
    artist_sort_tag TEXT,
    length_estimated INTEGER NOT NULL DEFAULT 0
);
INSERT INTO tracks_v12()sql") +
                    kColumns + ") SELECT " + kColumns + R"sql( FROM tracks WHERE cue_index=0;
DELETE FROM track_values WHERE track_id NOT IN (SELECT id FROM tracks_v12);
DROP TABLE tracks;
ALTER TABLE tracks_v12 RENAME TO tracks;
CREATE TABLE stats_v12 (
    file_id INTEGER PRIMARY KEY REFERENCES files(id),
    play_count INTEGER NOT NULL DEFAULT 0,
    last_played INTEGER,
    rating INTEGER CHECK (rating BETWEEN 1 AND 5),
    favorite INTEGER NOT NULL DEFAULT 0,
    detached INTEGER,
    listened_ms INTEGER NOT NULL DEFAULT 0
);
INSERT INTO stats_v12(file_id,play_count,last_played,rating,favorite,detached,listened_ms)
    SELECT file_id,SUM(play_count),MAX(last_played),MAX(rating),MAX(favorite),MAX(detached),SUM(listened_ms)
    FROM stats GROUP BY file_id;
DROP TABLE stats;
ALTER TABLE stats_v12 RENAME TO stats;
DROP INDEX play_events_track;
ALTER TABLE play_events DROP COLUMN cue_index;
CREATE INDEX play_events_track ON play_events(file_id);
DROP INDEX playlist_items_track;
ALTER TABLE playlist_items DROP COLUMN cue_index;
CREATE INDEX playlist_items_track ON playlist_items(file_id);
ALTER TABLE queue DROP COLUMN cue_index;
)sql");
            for (const auto& sql : tracksIndexesAndTriggers) db.exec(sql);
            if (db.prepare("PRAGMA foreign_key_check").step()) throw std::runtime_error("schema v12 left a dangling reference");
        },
        // An album is a favorite while any of its tracks carries the mark, so it follows its files through moves and rescans.
        [](sqlite::Database& db) { db.exec("ALTER TABLE stats ADD COLUMN album_favorite INTEGER NOT NULL DEFAULT 0;"); },
        // When a file joined the library: its creation time on disk in Unix seconds, or the time it was indexed when the
        // disk reports none or a future one; and when its track or album became a favorite (UTC milliseconds).
        [](sqlite::Database& db) {
            db.exec("ALTER TABLE files ADD COLUMN added INTEGER;"
                    "UPDATE files SET added=MIN(CAST(strftime('%s','now') AS INTEGER),CASE WHEN created>116444736000000000 "
                    "THEN (created-116444736000000000)/10000000 ELSE CAST(strftime('%s','now') AS INTEGER) END);"
                    "ALTER TABLE stats ADD COLUMN favorite_at INTEGER;"
                    "ALTER TABLE stats ADD COLUMN album_favorite_at INTEGER;");
        },
        // Artist and composer tags move to track_tags as written; track_values keeps the names they credit, split by
        // LibraryNameSplitter and derived again whenever the library learns names ("Aimer with chelly" credits both). The
        // names are derived after opening (updateLibraryNameRules), by the rules of the code that runs, not here.
        [](sqlite::Database& db) {
            db.exec(R"sql(
CREATE TABLE track_tags (
    track_id INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,
    field TEXT NOT NULL CHECK (field IN ('artist', 'composer')),
    position INTEGER NOT NULL,
    value TEXT NOT NULL,
    sort_source TEXT,
    PRIMARY KEY (track_id, field, position)
);
INSERT INTO track_tags(track_id,field,position,value,sort_source)
    SELECT track_id,field,position,value,sort_source FROM track_values WHERE field IN ('artist','composer');
)sql");
        },
        // Favorite artists and composers are kept by name, so they outlast rescans, moves and rebuilds, and come back
        // with a name that left the library and returned.
        [](sqlite::Database& db) {
            db.exec("CREATE TABLE favorite_names (field TEXT NOT NULL CHECK (field IN ('artist', 'composer')), name TEXT NOT "
                    "NULL, added INTEGER NOT NULL, PRIMARY KEY (field, name)) WITHOUT ROWID;");
        },
        // Artist pictures, one per name for an artist and a composer of that name: the user's own and one found in the
        // library or online, with what the latest lookup found, kept like favorites through rescans and rebuilds.
        [](sqlite::Database& db) {
            db.exec("CREATE TABLE artist_pictures (name TEXT PRIMARY KEY, chosen BLOB, found BLOB, source TEXT, outcome TEXT "
                    "CHECK (outcome IN ('found', 'none', 'ambiguous', 'failed')), online INTEGER NOT NULL DEFAULT 0, "
                    "checked INTEGER, mbid TEXT, candidates TEXT, author TEXT, license TEXT, license_url TEXT, page TEXT, "
                    "changed INTEGER NOT NULL DEFAULT 0);");
        },
        // ReplayGain analysis of a whole album (docs/Plan.md §5.9), beside each track's own; a track's analysis goes when
        // its file changes, and its album is analyzed again.
        [](sqlite::Database& db) {
            db.exec("ALTER TABLE tracks ADD COLUMN rg_analysis_album_gain REAL;"
                    "ALTER TABLE tracks ADD COLUMN rg_analysis_album_peak REAL;");
        },
        // Artists are searched in a trigram index of their own: in tracks_fts, a word every title holds made the artist
        // search read all of those titles to find the few artists (58 of 77 ms for 100k tracks).
        [](sqlite::Database& db) {
            db.exec(
                "CREATE VIRTUAL TABLE track_artists_fts USING fts5(artist_norm, content = 'tracks', content_rowid = 'id', "
                "tokenize = 'trigram');"
                "CREATE TRIGGER track_artists_fts_insert AFTER INSERT ON tracks BEGIN INSERT INTO "
                "track_artists_fts(rowid,artist_norm) VALUES(new.id,coalesce(new.artist_norm,new.artist,'')); END;"
                "CREATE TRIGGER track_artists_fts_update AFTER UPDATE ON tracks "
                "WHEN old.artist IS NOT new.artist OR old.artist_norm IS NOT new.artist_norm "
                "BEGIN INSERT INTO track_artists_fts(track_artists_fts,rowid,artist_norm) "
                "VALUES('delete',old.id,coalesce(old.artist_norm,old.artist,''));"
                "INSERT INTO track_artists_fts(rowid,artist_norm) VALUES(new.id,coalesce(new.artist_norm,new.artist,'')); END;"
                "CREATE TRIGGER track_artists_fts_delete AFTER DELETE ON tracks BEGIN INSERT INTO "
                "track_artists_fts(track_artists_fts,rowid,artist_norm) "
                "VALUES('delete',old.id,coalesce(old.artist_norm,old.artist,'')); END;"
                "INSERT INTO track_artists_fts(track_artists_fts) VALUES('rebuild');");
        },
        // When a file went missing (Unix seconds), as a complete scan of its reachable folder found; it is deleted after
        // 30 days unless it comes back. Files already missing start their 30 days at the upgrade.
        [](sqlite::Database& db) {
            db.exec("ALTER TABLE files ADD COLUMN missing_since INTEGER;"
                    "UPDATE files SET missing_since=CAST(strftime('%s','now') AS INTEGER) WHERE available=0;"
                    "CREATE TRIGGER files_found AFTER UPDATE OF available ON files "
                    "WHEN new.available=1 AND new.missing_since IS NOT NULL "
                    "BEGIN UPDATE files SET missing_since=NULL WHERE id=new.id; END;");
        },
        // A track's waveform for the playback bar (docs/Task-breakdown.md M6.6-R07), kept per file and dropped when the
        // file changes, so it is computed again.
        [](sqlite::Database& db) {
            db.exec("CREATE TABLE waveforms (file_id INTEGER PRIMARY KEY REFERENCES files(id) ON DELETE CASCADE, "
                    "peaks BLOB NOT NULL);"
                    "CREATE TRIGGER waveforms_file_changed AFTER UPDATE OF size, mtime ON files "
                    "WHEN old.size IS NOT new.size OR old.mtime IS NOT new.mtime "
                    "BEGIN DELETE FROM waveforms WHERE file_id=new.id; END;");
        },
        // The album rebuild after every scan batch finds a file's cover and drops the covers no album uses; without these
        // each batch read both tables whole for every album.
        [](sqlite::Database& db) {
            db.exec("CREATE INDEX albums_cover ON albums(cover_id);"
                    "CREATE INDEX covers_file ON covers(file_id);");
        },
        // The listings join every visible track to its file and root: from the rows, whose paths make the table several
        // times larger than this, each view read most of a 184 MB library at every start. The credits' artist names were
        // read row by row through the sort index.
        [](sqlite::Database& db) {
            db.exec("CREATE INDEX files_visible ON files(id,root_id) WHERE available=1;"
                    "CREATE INDEX track_values_value ON track_values(field,value);");
        },
        // Albums by artist sort by the album artist's sort key, taken from ALBUMARTISTSORT where a file has it.
        [](sqlite::Database& db) {
            db.exec("ALTER TABLE tracks ADD COLUMN album_artist_sort_tag TEXT;"
                    "ALTER TABLE albums ADD COLUMN artist_sort_key BLOB;");
        },
        // No listing shows the loudness measured from the audio, so writing it leaves the listings' revision alone; a
        // column added to tracks later is added to this trigger.
        [](sqlite::Database& db) {
            std::string columns;
            auto names = db.prepare("SELECT name FROM pragma_table_info('tracks') WHERE name NOT IN "
                                    "('rg_analysis_gain','rg_analysis_peak','rg_analysis_album_gain','rg_analysis_album_peak')");
            while (names.step()) columns += (columns.empty() ? "" : ",") + names.text(0);
            db.exec("DROP TRIGGER tracks_revision_update;"
                    "CREATE TRIGGER tracks_revision_update AFTER UPDATE OF " +
                    columns + " ON tracks BEGIN UPDATE library_revision SET value=value+1 WHERE id=1; END;");
        },
        // Zones (docs/Plan.md §5.12): each saves its queue under its zone's ID. The one queue saved before is kept under
        // the empty ID, which the Server gives to the zone of the output in use; each play records its zone's name.
        [](sqlite::Database& db) {
            db.exec("CREATE TABLE zone_queue (zone TEXT NOT NULL, position INTEGER NOT NULL, entry_id INTEGER NOT NULL, "
                    "file_id INTEGER REFERENCES files(id), path TEXT NOT NULL, start_frame INTEGER NOT NULL DEFAULT 0, "
                    "end_frame INTEGER, decoder TEXT, source_description TEXT NOT NULL, PRIMARY KEY (zone, position));"
                    "INSERT INTO zone_queue SELECT '',position,entry_id,file_id,path,start_frame,end_frame,decoder,"
                    "source_description FROM queue;"
                    "DROP TABLE queue;"
                    "ALTER TABLE zone_queue RENAME TO queue;"
                    "UPDATE app_state SET key=key||':' WHERE key IN ('session','session_order','session_automatic');"
                    "ALTER TABLE play_events ADD COLUMN zone TEXT;");
        },
        // One or two characters, which the full-text index cannot look up, are looked for in the names alone: reading
        // every track's row took 200 ms of a search over 93,149 tracks, these columns a third of it.
        [](sqlite::Database& db) { db.exec("CREATE INDEX tracks_search_text ON tracks(title_norm,artist_norm,album_norm);"); },
        // One or two Han, kana or Hangul characters still read every track's names in that index, 63 to 92 ms over
        // 93,149 tracks: each track's characters and character pairs in those scripts are kept to be looked up instead.
        [](sqlite::Database& db) {
            const auto grams = [](const char* row) {
                return std::format("json_each(cjk_grams(coalesce({0}.title_norm,''),coalesce({0}.artist_norm,''),"
                                   "coalesce({0}.album_norm,'')))",
                                   row);
            };
            db.exec("CREATE TABLE track_pairs(gram TEXT NOT NULL, track_id INTEGER NOT NULL, PRIMARY KEY(gram,track_id)) "
                    "WITHOUT ROWID;"
                    "INSERT OR IGNORE INTO track_pairs SELECT g.value,t.id FROM tracks t," +
                    grams("t") +
                    " g;"
                    "CREATE TRIGGER track_pairs_insert AFTER INSERT ON tracks BEGIN "
                    "INSERT OR IGNORE INTO track_pairs SELECT value,new.id FROM " +
                    grams("new") +
                    "; END;"
                    "CREATE TRIGGER track_pairs_update AFTER UPDATE OF title_norm,artist_norm,album_norm ON tracks "
                    "WHEN old.title_norm IS NOT new.title_norm OR old.artist_norm IS NOT new.artist_norm "
                    "OR old.album_norm IS NOT new.album_norm BEGIN "
                    "DELETE FROM track_pairs WHERE track_id=old.id AND gram IN (SELECT value FROM " +
                    grams("old") + "); INSERT OR IGNORE INTO track_pairs SELECT value,new.id FROM " + grams("new") +
                    "; END;"
                    "CREATE TRIGGER track_pairs_delete AFTER DELETE ON tracks BEGIN "
                    "DELETE FROM track_pairs WHERE track_id=old.id AND gram IN (SELECT value FROM " +
                    grams("old") + "); END;");
        },
        // Albums merged by hand (OP-R137): each album has an identity a rebuild gives it again, its folder, title and
        // album artist, and a merge joins the albums of one identity to another's; the tracks of each album joined keep
        // their discs after the album's own.
        [](sqlite::Database& db) {
            db.exec("ALTER TABLE albums ADD COLUMN identity TEXT;"
                    "CREATE INDEX albums_identity ON albums(identity);"
                    "ALTER TABLE tracks ADD COLUMN disc_shift INTEGER NOT NULL DEFAULT 0;"
                    "CREATE TABLE album_merges(member TEXT PRIMARY KEY, main TEXT NOT NULL, position INTEGER NOT NULL);");
        },
        // Tracks split into an album of their own and discs set by hand (OP-R138), kept by the file's path; a disc set
        // takes the place of the one the tags or folders give.
        [](sqlite::Database& db) {
            db.exec("CREATE TABLE track_corrections(path TEXT PRIMARY KEY, split_title TEXT, split_from TEXT, disc INTEGER);"
                    "ALTER TABLE tracks ADD COLUMN disc_set INTEGER;");
        },
        [](sqlite::Database& db) {
            db.exec("CREATE TABLE file_checks(file_id INTEGER PRIMARY KEY REFERENCES files(id) ON DELETE CASCADE, "
                    "checked_at INTEGER NOT NULL, run INTEGER NOT NULL, problem INTEGER, detail TEXT);"
                    "CREATE INDEX file_checks_run ON file_checks(run);");
        },
        [](sqlite::Database& db) { db.exec("CREATE TABLE hidden_duplicates(path TEXT PRIMARY KEY, kept TEXT NOT NULL);"); },
        // Tracks of a CUE sheet (docs/Plan.md §17.3): each is a file of its own below the one it is a part of, named by
        // that file and the track's number, so everything kept by file is kept by track; every other file is number 0.
        // cue_sheet is the text a .cue or a file's tags hold, cue_applied what the file was last cut by.
        [](sqlite::Database& db) {
            db.exec("ALTER TABLE files ADD COLUMN parent_id INTEGER REFERENCES files(id);"
                    "ALTER TABLE files ADD COLUMN subsong INTEGER NOT NULL DEFAULT 0;"
                    "ALTER TABLE files ADD COLUMN cue_sheet TEXT;"
                    "ALTER TABLE files ADD COLUMN cue_applied TEXT;"
                    "CREATE UNIQUE INDEX files_subsongs ON files(parent_id,subsong) WHERE parent_id IS NOT NULL;"
                    "CREATE INDEX files_cut ON files(folder_id) WHERE cue_sheet IS NOT NULL OR cue_applied IS NOT NULL;");
        },
    };
    return migrations;
}

void migrate(sqlite::Database& db, const std::vector<Migration>& migrations) {
    const int current = db.userVersion();
    if (std::cmp_greater(current, migrations.size()))
        throw std::runtime_error("library.db has schema version " + std::to_string(current) + ", newer than this program (" +
                                 std::to_string(migrations.size()) + ")");
    // Rebuilt tables are copied, dropped and renamed (https://sqlite.org/lang_altertable.html#otheralter); with foreign
    // keys enforced, dropping a parent table would delete its children. The pragma has no effect inside a transaction.
    db.exec("PRAGMA foreign_keys = OFF");
    try {
        for (int version = current; std::cmp_less(version, migrations.size()); version++) {
            sqlite::Transaction t(db);
            migrations[size_t(version)](db);
            db.setUserVersion(version + 1);
            t.commit();
        }
    } catch (...) {
        db.exec("PRAGMA foreign_keys = ON");
        throw;
    }
    db.exec("PRAGMA foreign_keys = ON");
}

} // namespace camel::server
