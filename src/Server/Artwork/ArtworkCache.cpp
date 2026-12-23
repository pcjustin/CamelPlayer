// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#include "Server/Artwork/ArtworkCache.h"
#include <webp/decode.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <future>
#include <map>
#include <set>
#include <thread>
#include <utility>
#include "Common/TrackPart.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Pictures.h"
#include "Common/platform/Threads.h"
#include "Common/util/Md5.h"
#include "Common/util/ScopeExit.h"
#include "Server/Library/DiskTurns.h"
#include "Server/Library/LibraryIdentity.h"
#include "Server/Library/LibraryScanner.h"

namespace camel::server {
namespace {
using Path = std::filesystem::path;
std::string digest(const void* bytes, size_t size) {
    Md5 md5;
    md5.update(bytes, size);
    return toHex(md5.finish());
}
std::string fileKey(const Path& path) {
    const auto version = library::fileVersion(path);
    Md5 md5;
    const auto identity = path.u8string();
    md5.update(identity.data(), identity.size());
    md5.update(&version.size, sizeof(version.size));
    md5.update(&version.mtime, sizeof(version.mtime));
    md5.update(&version.created, sizeof(version.created));
    md5.update(version.volumeKey.data(), version.volumeKey.size());
    md5.update(version.index.data(), version.index.size());
    return toHex(md5.finish());
}
std::string sourceKey(const ArtworkCandidate& image) {
    if (!image.bytes.empty()) return digest(image.bytes.data(), image.bytes.size());
    const auto size = std::filesystem::file_size(image.file);
    if (!size || size > kMaxArtworkBytes) throw std::runtime_error("artwork file size limit");
    return fileKey(image.file);
}
// Empty when cancelled, unreadable or over the size limit.
std::vector<uint8_t> readImage(const Path& file, const CancellationToken& token) {
    const auto size = std::filesystem::file_size(file);
    if (!size || size > kMaxArtworkBytes) return {};
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    std::ifstream input(file, std::ios::binary);
    for (size_t offset = 0; offset < bytes.size();) {
        if (token.cancelled()) return {};
        const auto count = std::min(size_t{64} * 1024, bytes.size() - offset);
        if (!input.read(reinterpret_cast<char*>(bytes.data() + offset), std::streamsize(count))) return {};
        offset += count;
    }
    return bytes;
}
std::optional<ArtworkCandidate> folderImage(const Path& path, const CancellationToken& token) {
    return findFolderArtworkFile(path, token);
}

bool withinLimits(platform::PictureSize size) {
    constexpr unsigned kLongestSide = 16384;
    constexpr uint64_t kMostPixels = 40'000'000;
    return size.width && size.height && size.width <= kLongestSide && size.height <= kLongestSide &&
           uint64_t(size.width) * size.height <= kMostPixels;
}

std::unique_ptr<platform::Picture> decodeWebp(const std::vector<uint8_t>& bytes) {
    int width = 0, height = 0;
    if (!WebPGetInfo(bytes.data(), bytes.size(), &width, &height) || width <= 0 || height <= 0) return nullptr;
    const platform::PictureSize size{unsigned(width), unsigned(height)};
    if (!withinLimits(size)) return nullptr;
    const std::unique_ptr<uint8_t, decltype(&WebPFree)> pixels(WebPDecodeBGRA(bytes.data(), bytes.size(), &width, &height),
                                                               WebPFree);
    return pixels ? platform::Picture::ofBgraPixels(size, pixels.get()) : nullptr;
}

std::unique_ptr<platform::Picture> decodeWithinLimits(const std::vector<uint8_t>& bytesThatOutliveIt) {
    auto picture = platform::Picture::ofFileBytes(bytesThatOutliveIt);
    if (!picture) return decodeWebp(bytesThatOutliveIt);
    return withinLimits(picture->size()) ? std::move(picture) : nullptr;
}

struct StoredCover {
    std::string key;
    bool embedded = false;
    Path file;
};

// Columns: source, path, size, mtime, volume_serial, file_index, created, volume_key.
StoredCover storedCover(const sqlite::Statement& row) {
    const auto source = row.text(0), path = row.text(1);
    const auto version = library::storedVersion(row, 2);
    Md5 md5;
    md5.update(source.data(), source.size());
    md5.update(path.data(), path.size());
    md5.update(&version.size, sizeof(version.size));
    md5.update(&version.mtime, sizeof(version.mtime));
    md5.update(&version.created, sizeof(version.created));
    md5.update(version.volumeKey.data(), version.volumeKey.size());
    md5.update(version.index.data(), version.index.size());
    return {"s" + toHex(md5.finish()), source == "embedded", pathFromUtf8(path)};
}

std::optional<StoredCover> albumCover(sqlite::Database& db, int64_t album) {
    auto row = db.prepare("SELECT c.source,f.path,f.size,f.mtime,f.volume_serial,f.file_index,f.created,f.volume_key "
                          "FROM albums a JOIN covers c ON c.id=a.cover_id JOIN files f ON f.id=c.file_id "
                          "JOIN roots r ON r.id=f.root_id WHERE a.id=? AND f.available=1 AND r.online=1 AND r.removed IS NULL");
    row.bind(1, album);
    if (!row.step()) return std::nullopt;
    return storedCover(row);
}

// The folder's own image, chosen like the scan chooses album covers, or else its first album's cover.
std::optional<StoredCover> folderCover(sqlite::Database& db, int64_t folder) {
    auto images = db.prepare("SELECT 'folder',f.path,f.size,f.mtime,f.volume_serial,f.file_index,f.created,f.volume_key "
                             "FROM files f JOIN roots r ON r.id=f.root_id WHERE f.folder_id=? AND f.kind='image' "
                             "AND f.available=1 AND r.online=1 AND r.removed IS NULL");
    images.bind(1, folder);
    std::optional<StoredCover> best;
    size_t bestRank = SIZE_MAX;
    while (images.step()) {
        const auto rank = folderArtworkRank(pathFromUtf8(images.text(1)));
        if (rank && rank->first < bestRank && images.integer(2) > 0 && std::cmp_less_equal(images.integer(2), kMaxArtworkBytes)) {
            bestRank = rank->first;
            best = storedCover(images);
        }
    }
    if (best) return best;
    auto child =
        db.prepare("WITH RECURSIVE below(id) AS (SELECT ? UNION ALL SELECT d.id FROM folders d JOIN below b ON d.parent_id=b.id) "
                   "SELECT a.id FROM albums a JOIN below b ON b.id=a.folder_id WHERE a.cover_id IS NOT NULL ORDER BY "
                   "a.sort_key,a.id LIMIT 1");
    child.bind(1, folder);
    return child.step() ? albumCover(db, child.integer(0)) : std::nullopt;
}
} // namespace

std::vector<uint8_t> squarePicture(const std::vector<uint8_t>& image, unsigned pixels) {
    if (image.empty() || image.size() > kMaxArtworkBytes) throw std::invalid_argument("not a picture");
    const auto picture = decodeWithinLimits(image);
    if (!picture) throw std::invalid_argument("not a picture");
    const auto [width, height] = picture->size();
    const unsigned side = std::min(width, height);
    const unsigned size = std::min(side, pixels);
    const platform::PictureArea middleOrTop{(width - side) / 2, 0, {side, side}};
    return picture->jpegScaledTo({size, size}, middleOrTop);
}

ArtworkCache::ArtworkCache(Path directory, uintmax_t maxBytes) : directory_(std::move(directory)), maxBytes_(maxBytes) {}

std::optional<ArtworkReference> ArtworkCache::get(const LibraryStore* store, const ArtworkRequest& request,
                                                  const CancellationToken& token) {
    if (token.cancelled()) return {};
    if (request.kind == ArtworkKind::Artist) return store ? artist(*store, request.name, token) : std::nullopt;
    int64_t trackAlbum = 0; // a library track's album, looked up once
    if (store) {
        try {
            if (request.kind != ArtworkKind::Track) {
                if (auto ref = stored(*store, request, token)) return ref;
            } else {
                // A library track shows its album's cover, so the playback bar reads nothing from the storage either.
                auto db = store->openReader();
                auto row = db.prepare("SELECT t.album_id FROM tracks t JOIN files f ON f.id=t.file_id "
                                      "WHERE f.path=? AND f.available=1 AND t.album_id IS NOT NULL LIMIT 1");
                if (row.bind(1, utf8Of(spelledLibraryPath(pathFromUtf8(request.path)))).step()) {
                    trackAlbum = row.integer(0);
                    if (auto ref = stored(*store, {ArtworkKind::Album, trackAlbum, {}, {}, request.pixels}, token)) return ref;
                }
            }
        } catch (const std::exception&) {
        }
    }
    // The storage is read without the lock, as for an album's cover: a slow share holds up no other cover.
    auto use = [&](const std::optional<ArtworkCandidate>& candidate) -> std::optional<ArtworkReference> {
        if (!candidate || token.cancelled()) return {};
        try {
            return generate(*candidate, token, {}, request.pixels);
        } catch (const std::exception&) {
            return {};
        }
    };
    auto track = [&](const Path& path) -> std::optional<ArtworkReference> {
        try {
            const auto key = fileKey(path);
            const auto memo = key + "-" + std::to_string(request.pixels);
            std::optional<std::optional<ArtworkReference>> remembered;
            {
                std::lock_guard lock(mutex_);
                if (const auto found = embedded_.find(memo); found != embedded_.end()) remembered = found->second;
            }
            if (remembered) {
                if (!*remembered) return {};
                std::error_code ec;
                if (std::filesystem::exists((*remembered)->path, ec)) {
                    std::filesystem::last_write_time((*remembered)->path, std::filesystem::file_time_type::clock::now(), ec);
                    return *remembered;
                }
            }
            ArtworkQuery query;
            query.firstTrack = path;
            auto images = makeEmbeddedArtworkProvider()->find(query, token);
            if (token.cancelled() || fileKey(path) != key) return {};
            auto result = images.empty() ? std::nullopt : use(std::move(images.front()));
            std::lock_guard lock(mutex_);
            if (embedded_.size() >= 256) embedded_.erase(embedded_.begin());
            if (!token.cancelled() && (images.empty() || result)) embedded_[memo] = result;
            return result;
        } catch (const std::exception&) {
            return {};
        }
    };
    try {
        Path folder, first;
        int64_t album = request.id;
        if (request.kind == ArtworkKind::Track) {
            first = audioFileOf(pathFromUtf8(request.path));
            if (auto ref = track(first)) return ref;
            folder = first.parent_path();
            album = trackAlbum;
        } else if (request.kind == ArtworkKind::Folder && store) {
            auto db = store->openReader();
            auto row = db.prepare(
                "SELECT d.path FROM folders d JOIN roots r ON r.id=d.root_id WHERE d.id=? AND r.online=1 AND r.removed IS NULL");
            row.bind(1, request.id);
            if (!row.step()) return {};
            folder = pathFromUtf8(row.text(0));
            if (auto ref = use(folderImage(folder, token))) return ref;
            auto child = db.prepare(
                "WITH RECURSIVE below(id) AS (SELECT ? UNION ALL SELECT d.id FROM folders d JOIN below b ON d.parent_id=b.id) "
                "SELECT a.id FROM albums a JOIN below b ON b.id=a.folder_id ORDER BY a.sort_key,a.id LIMIT 1");
            child.bind(1, request.id);
            if (!child.step()) return {};
            album = child.integer(0);
        }
        if (album && store) {
            auto db = store->openReader();
            auto row = db.prepare("SELECT d.path FROM albums a JOIN folders d ON d.id=a.folder_id JOIN roots r ON r.id=d.root_id "
                                  "WHERE a.id=? AND r.online=1 AND r.removed IS NULL");
            row.bind(1, album);
            if (!row.step()) return {};
            folder = pathFromUtf8(row.text(0));
            auto source =
                db.prepare("SELECT f.path FROM tracks t JOIN files f ON f.id=t.file_id WHERE t.album_id=? AND f.available=1 "
                           "ORDER BY t.disc_number,t.track_number,t.id LIMIT 1");
            source.bind(1, album);
            if (source.step()) {
                first = audioFileOf(pathFromUtf8(source.text(0)));
                folder = first.parent_path();
            }
        }
        if (auto ref = use(folderImage(folder, token))) return ref;
        if (!first.empty())
            if (auto ref = track(first)) return ref;
        if (isDiscFolderName(utf8Of(folder.filename()))) return use(folderImage(folder.parent_path(), token));
    } catch (const std::exception&) {
    }
    return {};
}

// Album and folder covers on a NAS were looked up again on every request: the folder listed, the image file opened and
// embedded art read from the track, one request at a time behind the cache lock (docs/Plan.md §12.1).
std::optional<ArtworkReference> ArtworkCache::stored(const LibraryStore& store, const ArtworkRequest& request,
                                                     const CancellationToken& token) {
    auto db = store.openReader();
    const auto cover = request.kind == ArtworkKind::Album ? albumCover(db, request.id) : folderCover(db, request.id);
    if (!cover) return std::nullopt;
    const auto key = cover->key + "-" + std::to_string(request.pixels);
    const auto target = directory_ / (key + ".jpg");
    std::error_code ec;
    if (std::filesystem::is_regular_file(target, ec) && std::filesystem::file_size(target, ec) > 0) {
        std::filesystem::last_write_time(target, std::filesystem::file_time_type::clock::now(), ec);
        return ArtworkReference{key, target};
    }
    if (token.cancelled()) return std::nullopt;
    ArtworkCandidate image;
    if (cover->embedded) {
        ArtworkQuery query;
        query.firstTrack = cover->file;
        auto images = makeEmbeddedArtworkProvider()->find(query, token);
        if (images.empty()) return std::nullopt;
        image = std::move(images.front());
    } else {
        image.file = cover->file;
        image.bytes = readImage(cover->file, token);
        if (image.bytes.empty()) return std::nullopt;
    }
    return generate(image, token, cover->key, request.pixels);
}

// The picture the library keeps for a name; its key follows the picture's last change.
std::optional<ArtworkReference> ArtworkCache::artist(const LibraryStore& store, const std::string& name,
                                                     const CancellationToken& token) {
    try {
        auto db = store.openReader();
        auto row = db.prepare("SELECT changed FROM artist_pictures WHERE name=? AND (chosen IS NOT NULL OR found IS NOT NULL)");
        if (!row.bind(1, name).step()) return std::nullopt;
        const auto changed = row.integer(0);
        Md5 md5;
        md5.update(name.data(), name.size());
        md5.update(&changed, sizeof(changed));
        const auto key = "p" + toHex(md5.finish());
        const auto target = directory_ / (key + "-" + std::to_string(kPixels) + ".jpg");
        std::error_code ec;
        if (std::filesystem::is_regular_file(target, ec) && std::filesystem::file_size(target, ec) > 0) {
            std::filesystem::last_write_time(target, std::filesystem::file_time_type::clock::now(), ec);
            return ArtworkReference{key + "-" + std::to_string(kPixels), target};
        }
        auto picture = db.prepare("SELECT coalesce(chosen,found) FROM artist_pictures WHERE name=?");
        if (!picture.bind(1, name).step() || picture.isNull(0)) return std::nullopt;
        ArtworkCandidate image;
        image.bytes = picture.blob(0);
        return generate(image, token, key);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

size_t ArtworkCache::prepare(const LibraryStore& store, const std::function<bool()>& yield, const CancellationToken& token,
                             unsigned workerCount) {
    const std::pair changes{store.fileChanges(), store.albumChanges()};
    {
        std::lock_guard lock(mutex_);
        if (prepared_ == changes) return 0;
    }
    std::vector<int64_t> albums;
    {
        auto db = store.openReader();
        auto rows = db.prepare("SELECT id FROM albums WHERE cover_id IS NOT NULL ORDER BY sort_key,id");
        while (rows.step()) albums.push_back(rows.integer(0));
    }
    if (yield && yield()) return 0;
    // Up to four covers at a time at High: on a NAS each mostly waits for the disk. When `yield` asks for the storage
    // (playback, a cover being shown), the reads in flight stop at their next chunk. A worker the scan speed leaves out
    // waits.
    auto reading = token.child();
    std::atomic<size_t> next = 0, made = 0;
    // Past where trim() cuts the cache down to, each thumbnail made would delete another, to be read from the storage again.
    const auto full = [this] {
        std::lock_guard lock(mutex_);
        std::error_code ec;
        if (!diskBytes_ && std::filesystem::is_directory(directory_, ec)) trim();
        return diskBytes_ && *diskBytes_ >= maxBytes_ / 10 * 9;
    };
    const unsigned count = std::clamp(workerCount, 1u, 4u);
    std::vector<std::future<void>> workers;
    workers.reserve(count);
    for (unsigned i = 0; i < count; ++i)
        workers.push_back(std::async(std::launch::async, [&, i] {
            const auto turn = [&] {
                while (!reading.cancelled() && next < albums.size() &&
                       i >= store.backgroundWorkers(BackgroundWork::Covers, count))
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                return !reading.cancelled();
            };
            // Only the warmer works at background priority: a cover being shown is made at the caller's.
            const platform::BackgroundMode background(platform::BackgroundMode::Ends::IfItBegan);
            auto db = store.openReader();
            for (size_t at; turn() && (at = next++) < albums.size();) {
                const auto cover = albumCover(db, albums[at]);
                std::error_code ec;
                if (!cover || std::filesystem::exists(directory_ / (cover->key + "-" + std::to_string(kPixels) + ".jpg"), ec))
                    continue;
                {
                    std::lock_guard lock(failedMutex_);
                    if (failed_.contains(cover->key)) continue;
                }
                if (full()) {
                    next = albums.size();
                    break;
                }
                bool done = false;
                try {
                    const auto diskTurn = library::diskTurns().turn(cover->file);
                    done = stored(store, {ArtworkKind::Album, albums[at], {}}, reading).has_value();
                } catch (const std::exception&) {
                }
                if (done) {
                    ++made;
                } else if (!reading.cancelled() && std::filesystem::exists(cover->file, ec)) { // else it is away
                    std::lock_guard lock(failedMutex_);
                    failed_.insert(cover->key);
                }
            }
        }));
    bool complete = true;
    for (auto& worker : workers) {
        while (worker.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready)
            if (yield && yield()) reading.cancel();
        try {
            worker.get();
        } catch (const std::exception&) {
            complete = false;
        }
    }
    if (complete && !reading.cancelled()) {
        std::lock_guard lock(mutex_);
        prepared_ = changes;
    }
    return made;
}

size_t ArtworkCache::forgetDeleted(const LibraryStore& store) {
    std::set<std::string> kept;
    {
        auto db = store.openReader();
        auto rows = db.prepare("SELECT 'folder',path,size,mtime,volume_serial,file_index,created,volume_key FROM files "
                               "WHERE kind='image' UNION ALL "
                               "SELECT c.source,f.path,f.size,f.mtime,f.volume_serial,f.file_index,f.created,f.volume_key "
                               "FROM covers c JOIN files f ON f.id=c.file_id WHERE c.source='embedded'");
        while (rows.step()) kept.insert(storedCover(rows).key);
    }
    std::lock_guard lock(mutex_);
    size_t removed = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(directory_, ec)) {
        const auto name = utf8Of(entry.path().stem());
        if (!name.starts_with('s') || kept.contains(name.substr(0, name.find('-')))) continue;
        if (std::filesystem::remove(entry.path(), ec)) ++removed;
    }
    if (removed) diskBytes_.reset();
    return removed;
}

std::optional<ArtworkReference> ArtworkCache::thumbnail(const ArtworkCandidate& image, const CancellationToken& token) {
    try {
        return generate(image, token);
    } catch (const std::exception&) {
        return {};
    }
}

std::optional<ArtworkReference> ArtworkCache::generate(const ArtworkCandidate& image, const CancellationToken& token,
                                                       const std::string& stableKey, unsigned pixels) {
    if (token.cancelled() || image.bytes.size() > kMaxArtworkBytes) return {};
    const auto key = (stableKey.empty() ? sourceKey(image) : stableKey) + "-" + std::to_string(pixels);
    const auto target = directory_ / (key + ".jpg");
    std::filesystem::create_directories(directory_);
    {
        std::lock_guard lock(mutex_);
        if (!diskBytes_) trim();
    }
    std::error_code ec;
    if (std::filesystem::is_regular_file(target, ec) && std::filesystem::file_size(target, ec) > 0) {
        std::filesystem::last_write_time(target, std::filesystem::file_time_type::clock::now(), ec);
        return ArtworkReference{key, target};
    }
    auto bytes = image.bytes;
    if (bytes.empty()) {
        bytes = readImage(image.file, token);
        if (bytes.empty()) return {};
        if (stableKey.empty() && sourceKey(image) + "-" + std::to_string(pixels) != key) return {};
    }
    if (bytes.empty() || token.cancelled()) return {};
    const auto picture = decodeWithinLimits(bytes);
    if (!picture || token.cancelled()) return {};
    const auto [width, height] = picture->size();
    const double scale = std::min(1.0, double(pixels) / std::max(width, height));
    const auto jpeg = picture->jpegScaledTo({std::max(1u, unsigned(width * scale)), std::max(1u, unsigned(height * scale))});
    const auto temporary = Path(target).concat("." + std::to_string(platform::threadId()) + ".tmp");
    const auto cleanup = ScopeExit([&] { std::filesystem::remove(temporary, ec); });
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(jpeg.data()), std::streamsize(jpeg.size()));
        output.close();
        if (!output) throw std::runtime_error("the thumbnail could not be written");
    }
    if (token.cancelled()) return {};
    std::lock_guard lock(mutex_);
    if (std::filesystem::is_regular_file(target, ec) && std::filesystem::file_size(target, ec) > 0)
        return ArtworkReference{key, target}; // made meanwhile for another caller
    std::filesystem::rename(temporary, target);
    if (diskBytes_) *diskBytes_ += std::filesystem::file_size(target);
    trim();
    if (!std::filesystem::exists(target)) return {};
    return ArtworkReference{key, target};
}

void ArtworkCache::clear() {
    std::lock_guard lock(mutex_);
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(directory_, error))
        std::filesystem::remove_all(entry.path(), error); // a thumbnail being read stays until its reader closes it
    embedded_.clear();
    diskBytes_.reset();
    prepared_.reset();
    std::lock_guard failedLock(failedMutex_);
    failed_.clear();
}

void ArtworkCache::trim() {
    if (diskBytes_ && *diskBytes_ <= maxBytes_) return;
    std::vector<std::filesystem::directory_entry> files;
    uintmax_t bytes = 0;
    for (const auto& entry : std::filesystem::directory_iterator(directory_)) {
        if (!entry.is_regular_file() || entry.path().extension() != L".jpg") continue;
        files.push_back(entry);
        bytes += entry.file_size();
    }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.last_write_time() < b.last_write_time(); });
    // Down to 90 %, so the thumbnails after this one fit without listing the folder again; that margin never takes the
    // newest, the one just made.
    const uintmax_t keep = bytes > maxBytes_ ? maxBytes_ / 10 * 9 : maxBytes_;
    for (const auto& entry : files) {
        if (bytes <= keep || (bytes <= maxBytes_ && &entry == &files.back())) break;
        const auto size = entry.file_size();
        std::error_code ec;
        if (std::filesystem::remove(entry.path(), ec)) bytes -= size;
    }
    diskBytes_ = bytes;
}
} // namespace camel::server
