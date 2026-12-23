// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Library/ArtistPictures.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cwctype>
#include <fstream>
#include <optional>
#include <span>
#include <stdexcept>
#include <thread>

#include "Common/TrackPart.h"
#include "Common/platform/Paths.h"
#include "Server/Artwork/ArtworkCache.h"
#include "Server/Library/LibraryViews.h"

namespace camel::server {

namespace {

using json = nlohmann::json;

constexpr int64_t kMinute = 60'000;
constexpr int64_t kRetryAfter = int64_t{30} * 24 * 60 * kMinute;

int64_t now() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

struct Row {
    ArtistPicture picture;
    std::optional<std::string> outcome; // none before the first lookup
    bool online = false;
    int64_t checked = 0;
    bool ranked = true; // candidates kept before they were ordered by the library's albums are looked up again
};

Row readRow(const LibraryStore& store, const std::string& name) {
    auto db = store.openReader();
    auto query = db.prepare("SELECT chosen IS NOT NULL,found IS NOT NULL,source,outcome,online,checked,mbid,candidates,"
                            "author,license,license_url,page FROM artist_pictures WHERE name=?");
    Row row;
    if (!query.bind(1, name).step()) return row;
    auto& p = row.picture;
    p.chosen = query.integer(0) != 0;
    p.found = query.integer(1) != 0;
    p.source = query.text(2);
    if (!query.isNull(3)) row.outcome = query.text(3);
    row.online = query.integer(4) != 0;
    row.checked = query.integer(5);
    p.mbid = query.text(6);
    if (!query.isNull(7))
        for (const auto& c : json::parse(query.text(7))) {
            p.candidates.push_back({c.value("mbid", ""), c.value("name", ""), c.value("description", ""), c.value("albums", 0)});
            row.ranked = row.ranked && c.contains("albums");
        }
    p.author = query.text(8);
    p.license = query.text(9);
    p.licenseUrl = query.text(10);
    p.page = query.text(11);
    return row;
}

bool due(const Row& row, bool online, int64_t at) {
    if (row.picture.chosen || row.picture.found) return false;
    if (!row.outcome) return true;
    const auto age = at - row.checked;
    if (*row.outcome == "failed") return age >= kMinute;
    if (*row.outcome == "ambiguous") return online && (age >= kRetryAfter || !row.ranked);
    return (online && !row.online) || age >= kRetryAfter;
}

// What a lookup keeps; the found picture and its attribution only with `replaceFound`.
struct Record {
    std::string outcome;
    bool online = false;
    int64_t checked = 0;
    std::string mbid;
    std::vector<ArtistCandidate> candidates;
    bool replaceFound = false;
    std::vector<uint8_t> found; // empty clears it
    std::string source, author, license, licenseUrl, page;
};

void record(LibraryStore& store, const std::string& name, const Record& r) {
    store
        .write([&](sqlite::Database& db) {
            db.prepare("INSERT INTO artist_pictures(name) VALUES(?) ON CONFLICT(name) DO NOTHING").bind(1, name).run();
            auto update = db.prepare("UPDATE artist_pictures SET outcome=?2,online=?3,checked=?4,mbid=?5,candidates=?6 "
                                     "WHERE name=?1");
            update.bind(1, name).bind(2, r.outcome).bind(3, int64_t(r.online)).bind(4, r.checked);
            if (r.mbid.empty())
                update.bindNull(5);
            else
                update.bind(5, r.mbid);
            if (r.candidates.empty()) {
                update.bindNull(6);
            } else {
                auto list = json::array();
                for (const auto& c : r.candidates)
                    list.push_back({{"mbid", c.mbid}, {"name", c.name}, {"description", c.description}, {"albums", c.albums}});
                update.bind(6, list.dump());
            }
            update.run();
            if (!r.replaceFound) return;
            auto picture = db.prepare("UPDATE artist_pictures SET found=?2,source=?3,author=?4,license=?5,license_url=?6,"
                                      "page=?7,changed=max(changed+1,?8) WHERE name=?1");
            picture.bind(1, name);
            if (r.found.empty())
                picture.bindNull(2).bindNull(3);
            else
                picture.bind(2, std::span<const uint8_t>(r.found)).bind(3, r.source);
            picture.bind(4, r.author).bind(5, r.license).bind(6, r.licenseUrl).bind(7, r.page).bind(8, now());
            picture.run();
        })
        .get();
}

Record recordOf(const Row& row) {
    Record r;
    r.mbid = row.picture.mbid;
    r.candidates = row.picture.candidates;
    return r;
}

// Takes what the online lookup found into `r`. Candidates come only from a search; a known artist keeps the ones of
// the search that offered it.
void take(Record& r, online::Found& found) {
    r.mbid = found.mbid;
    if (!found.candidates.empty())
        r.candidates = found.candidates.size() > 1 ? std::move(found.candidates) : decltype(r.candidates){};
    if (r.mbid.empty() && r.candidates.size() > 1) {
        r.outcome = "ambiguous";
        return;
    }
    r.outcome = "none";
    if (!found.image || found.bytes.empty()) return;
    try {
        r.found = squarePicture(found.bytes, kArtistPicturePixels);
    } catch (const std::exception&) {
        return;
    }
    r.outcome = "found";
    r.replaceFound = true;
    r.source = "commons";
    r.author = found.image->author;
    r.license = found.image->license;
    r.licenseUrl = found.image->licenseUrl;
    r.page = found.image->page;
}

std::vector<uint8_t> readFile(const std::filesystem::path& file) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(file, ec);
    if (ec || !size || size > kMaxArtworkBytes) return {};
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    std::ifstream in(file, std::ios::binary);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size()))) return {};
    return bytes;
}

struct Local {
    std::vector<uint8_t> bytes;
    std::string source;
};

// The library's albums, years and genres of the tracks credited to `name`.
online::ArtistClues cluesOf(const LibraryStore& store, const std::string& name) {
    online::ArtistClues clues;
    auto db = store.openReader();
    const char* credited = "FROM track_values v JOIN tracks t ON t.id=v.track_id WHERE v.field='artist' AND v.value=?1";
    auto albums = db.prepare(std::string("SELECT t.album ") + credited +
                             " AND COALESCE(t.album,'')<>'' GROUP BY t.album ORDER BY COUNT(*) DESC, t.album LIMIT 3");
    albums.bind(1, name);
    while (albums.step()) clues.albums.push_back(albums.text(0));
    auto years = db.prepare(std::string("SELECT MIN(t.year),MAX(t.year) ") + credited + " AND t.year>0");
    if (years.bind(1, name).step() && !years.isNull(0)) {
        clues.firstYear = int(years.integer(0));
        clues.lastYear = int(years.integer(1));
    }
    auto genres = db.prepare("SELECT DISTINCT g.value FROM track_values v JOIN track_values g ON g.track_id=v.track_id AND "
                             "g.field='genre' WHERE v.field='artist' AND v.value=?1 LIMIT 10");
    genres.bind(1, name);
    while (genres.step()) clues.genres.push_back(genres.text(0));
    return clues;
}

// `away` is set when a file the library lists is not there, as while its storage is away.
std::optional<Local> localPicture(const LibraryStore& store, const std::string& name, const CancellationToken& token,
                                  bool& away) {
    std::vector<std::filesystem::path> images, tracks;
    {
        auto db = store.openReader();
        auto files = db.prepare("SELECT f.path FROM folders d JOIN files f ON f.folder_id=d.id JOIN roots r ON r.id=f.root_id "
                                "WHERE d.name=? AND f.kind='image' AND f.available=1 AND r.online=1 AND r.removed IS NULL");
        files.bind(1, name);
        while (files.step()) images.push_back(pathFromUtf8(files.text(0)));
        // A few of the tracks credited to the name alone, from different albums.
        auto credited = db.prepare("SELECT f.path FROM track_values v JOIN tracks t ON t.id=v.track_id JOIN files f ON "
                                   "f.id=t.file_id JOIN roots r ON r.id=f.root_id WHERE v.field='artist' AND v.value=? AND "
                                   "f.available=1 AND r.online=1 AND r.removed IS NULL GROUP BY t.album_id LIMIT 3");
        credited.bind(1, name);
        while (credited.step()) tracks.push_back(audioFileOf(pathFromUtf8(credited.text(0))));
    }
    std::error_code error;
    for (const auto* wanted : {L"artist.jpg", L"artist.jpeg", L"artist.png", L"artist.webp"})
        for (const auto& image : images) {
            auto file = image.filename().wstring();
            std::transform(file.begin(), file.end(), file.begin(), [](wchar_t c) { return wchar_t(std::towlower(c)); });
            if (file != wanted || token.cancelled()) continue;
            if (auto bytes = readFile(image); !bytes.empty()) return Local{std::move(bytes), "folder"};
            away = away || !std::filesystem::exists(image, error);
        }
    const auto embedded = makeEmbeddedArtistPictureProvider();
    for (const auto& track : tracks) {
        if (token.cancelled()) return std::nullopt;
        ArtworkQuery query;
        query.firstTrack = track;
        try {
            auto found = embedded->find(query, token);
            if (!found.empty()) return Local{std::move(found.front().bytes), embedded->id()};
        } catch (const std::exception&) {
            // An unreadable track is passed over.
        }
        away = away || !std::filesystem::exists(track, error);
    }
    return std::nullopt;
}

} // namespace

ArtistPicture artistPicture(const LibraryStore& store, const std::string& name) {
    return readRow(store, name).picture;
}

ArtistPicture lookUpArtistPicture(LibraryStore& store, const std::string& name, bool online, const online::Services& services,
                                  const CancellationToken& token) {
    const auto row = readRow(store, name);
    const auto at = now();
    if (name.empty() || !due(row, online, at)) return row.picture;
    auto r = recordOf(row);
    r.online = online;
    r.checked = at;
    // The library was searched at the last lookup; a NAS takes seconds to read tracks again just to go online.
    const bool searched = row.outcome && at - row.checked < kRetryAfter;
    bool away = false;
    if (auto local = searched ? std::nullopt : localPicture(store, name, token, away)) {
        try {
            r.found = squarePicture(local->bytes, kArtistPicturePixels);
            r.replaceFound = true;
            r.source = local->source;
            r.outcome = "found";
        } catch (const std::exception&) {
            // An unreadable local picture leaves the online lookup to find one.
        }
    }
    if (token.cancelled()) return row.picture;
    if (!r.replaceFound) {
        if (!online) {
            r.outcome = "none";
        } else {
            try {
                auto found = r.mbid.empty() ? online::findArtistPicture(name, cluesOf(store, name), services, token)
                                            : online::pictureOf(r.mbid, services, token);
                take(r, found);
            } catch (const std::exception&) {
                if (token.cancelled()) return row.picture;
                r.outcome = "failed";
            }
        }
    }
    // Recorded, nothing found would keep the library from being searched for thirty days.
    if (away && !r.replaceFound && r.outcome != "ambiguous") return row.picture;
    record(store, name, r);
    return artistPicture(store, name);
}

ArtistPicture setArtistPicture(LibraryStore& store, const std::string& name, const std::vector<uint8_t>& image) {
    if (name.empty()) throw std::invalid_argument("no artist name");
    const auto picture = squarePicture(image, kArtistPicturePixels);
    store
        .write([&](sqlite::Database& db) {
            db.prepare("INSERT INTO artist_pictures(name,chosen,changed) VALUES(?1,?2,?3) ON CONFLICT(name) DO UPDATE SET "
                       "chosen=excluded.chosen,changed=max(changed+1,excluded.changed)")
                .bind(1, name)
                .bind(2, std::span<const uint8_t>(picture))
                .bind(3, now())
                .run();
        })
        .get();
    return artistPicture(store, name);
}

ArtistPicture removeArtistPicture(LibraryStore& store, const std::string& name) {
    store
        .write([&](sqlite::Database& db) {
            db.prepare("UPDATE artist_pictures SET chosen=NULL,changed=max(changed+1,?2) WHERE name=?1 AND chosen IS NOT NULL")
                .bind(1, name)
                .bind(2, now())
                .run();
        })
        .get();
    return artistPicture(store, name);
}

ArtistPicture chooseArtistCandidate(LibraryStore& store, const std::string& name, const std::string& mbid,
                                    const online::Services& services, const CancellationToken& token) {
    const auto row = readRow(store, name);
    if (std::ranges::none_of(row.picture.candidates, [&](const ArtistCandidate& c) { return c.mbid == mbid; }))
        throw std::invalid_argument("not one of the name's artists");
    auto r = recordOf(row);
    r.online = true;
    r.checked = now();
    auto found = online::pictureOf(mbid, services, token);
    take(r, found);
    r.replaceFound = true; // the picture of another artist of the name goes
    record(store, name, r);
    return artistPicture(store, name);
}

ArtistPictureCounts findArtistPictures(LibraryStore& store, const ArtistPictureJob& job, const CancellationToken& token) {
    ArtistPictureCounts counts;
    // The names are read once a scan under way has written its tracks.
    while (!token.cancelled() && job.waiting && job.waiting()) std::this_thread::sleep_for(std::chrono::milliseconds(200));
    if (token.cancelled()) return counts;
    for (const auto& [name, track] : artistPictureNames(store)) {
        while (!token.cancelled() && ((job.waiting && job.waiting()) || (job.pace && job.pace(track) == BackgroundPace::Wait)))
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        if (token.cancelled()) break;
        const bool online = job.online && job.online();
        if (!due(readRow(store, name), online, now())) continue;
        const auto picture = lookUpArtistPicture(store, name, online, job.services, token);
        if (token.cancelled()) break;
        if (picture.found)
            ++counts.found;
        else if (picture.candidates.size() > 1)
            ++counts.ambiguous;
        else
            ++counts.none;
    }
    return counts;
}

} // namespace camel::server
