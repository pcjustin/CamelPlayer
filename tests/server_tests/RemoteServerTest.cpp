// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#include <gtest/gtest.h>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <sys/socket.h>
#include <sys/stat.h>
#endif

#include <taglib/flacfile.h>
#if defined(_WIN32)
#include <wil/resource.h>
#endif

#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

#include "OutputBridge/CaptureOutput.h"
#include "Server/Api/ApiCalls.h"
#include "Server/Api/ApiJson.h"
#include "Server/Api/ApiTypesJson.h"
#include "Server/Artwork/ArtworkCache.h"
#include "Server/Library/LibraryScanner.h"
#include "Server/Remote/ApiServer.h"
#include "Server/Remote/ApiSession.h"
#include "Server/Remote/Connection.h"
#include "Server/Remote/RemoteServer.h"
#include "Common/util/ReadWholeFile.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Sockets.h"
#include "Common/util/ReasonedError.h"
#include "TestUtil.h"
#include "UnwritableFile.h"

using namespace camel::server;
using nlohmann::json;

namespace {

class RemoteServerTest : public ::testing::Test {
protected:
    std::filesystem::path dir;
    std::unique_ptr<LocalServer> local;
    std::unique_ptr<ApiServer> api;
    std::unique_ptr<RemoteServer> remote;

    void SetUp() override {
        dir = testutil::tempDir() / "remote-server" /
              (std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()) + "-" +
               std::to_string(camel::platform::processId()) + "-" +
               std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(dir / "music");
        std::filesystem::create_directories(dir / "data");
        for (const auto& [artist, album] : {std::pair{"Amy", "First"}, {"Amy", "Second"}, {"Bea", "Third"}}) {
            const auto file = dir / "music" / (std::string(artist) + "-" + album + ".flac");
            std::filesystem::copy_file(testutil::testFile("16-44.1k"), file);
            TagLib::FLAC::File tags(file.c_str());
            tags.tag()->setArtist(artist);
            tags.tag()->setAlbum(album);
            tags.tag()->setTitle(std::string(album) + " Song");
            ASSERT_TRUE(tags.save());
        }
        {
            LibraryStore store(dir / "data");
            LibraryScanner scanner(store);
            ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
        }
        local = std::make_unique<LocalServer>(camel::Settings{}, dir / "data" / "settings.json");
        ApiServer::Options options;
        options.port = 0;
        options.loopbackOnly = true;
        options.serverId = "test-server";
        options.serverName = "Test PC";
        options.uploads = dir / "data" / "uploads";
        api = std::make_unique<ApiServer>(*local, options);
        remote = connect();
    }

    void TearDown() override {
        remote.reset();
        api.reset();
        if (local) local->shutdown();
        local.reset();
    }

    std::string token; // this test's Control point's, which claimed the Server

    std::unique_ptr<RemoteServer> connect(std::string with = {}) {
        if (with.empty()) {
            if (token.empty()) token = RemoteServer::pair("127.0.0.1", api->port(), "Test Control", "").token;
            with = token;
        }
        RemoteServer::Options options;
        options.host = "127.0.0.1";
        options.port = api->port();
        options.cache = dir / "cache";
        options.token = with;
        return std::make_unique<RemoteServer>(options);
    }

    // Waits until no scan runs and the library's revision has stood still for two seconds.
    void waitForStillLibrary() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30) * testutil::kSlowdown;
        auto revision = local->browseTracks(0, 1, std::nullopt).revision;
        auto stillSince = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            const auto now = local->browseTracks(0, 1, std::nullopt).revision;
            if (now != revision || local->libraryScanProgress().scans) {
                revision = now;
                stillSince = std::chrono::steady_clock::now();
            } else if (std::chrono::steady_clock::now() - stillSince >= std::chrono::seconds(2)) {
                return;
            }
        }
        FAIL() << "the library never stood still";
    }

    // Waits until `remote` shows the local Server's latest state.
    void waitForSameState() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5) * testutil::kSlowdown;
        while (std::chrono::steady_clock::now() < deadline) {
            if (toJson(remote->snapshot()) == toJson(local->snapshot())) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        FAIL() << "the remote snapshot never matched";
    }
};

// The client side of a WebSocket to `port`, past the handshake, to send what RemoteServer never would.
std::unique_ptr<remote::Connection> rawConnection(uint16_t port, const std::string& token) {
    const camel::platform::Socket s = camel::platform::openTcp();
    EXPECT_EQ(camel::platform::connectWithin(s, camel::platform::Endpoint{camel::platform::kLoopbackAddress, port},
                                             std::chrono::seconds(2)),
              camel::platform::Reach::Connected);
    camel::platform::setBlocking(s, true);
    remote::sendAll(s, std::string("GET /api HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                                   "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n") +
                           "Authorization: Bearer " + token + "\r\n\r\n");
    std::string rest;
    const auto head = remote::readHead(s, rest, 16384, std::chrono::seconds(2));
    EXPECT_TRUE(head && head->starts_with("HTTP/1.1 101"));
    return std::make_unique<remote::Connection>(s, true, rest);
}

} // namespace

TEST(LibraryTrackJson, ReadsATrackWithoutALengthFromAnOlderServer) {
    json track = LibraryTrack{1, "Song", "Amy", "Album", "/song.flac", 2, 2500};
    EXPECT_EQ(track.get<LibraryTrack>().durationMs, 2500);
    track.erase("durationMs");
    EXPECT_EQ(track.get<LibraryTrack>().durationMs, 0);
    EXPECT_EQ(track.get<LibraryTrack>().file, 2);
}

// TC-R01: the window's calls answer the same through the Server API as from the Server itself.
TEST_F(RemoteServerTest, EveryCallAnswersAsTheServersOwn) {
    const IServer& server = *local;
    // The start's work on the library, its scan and the tracks' search text, changes its revision a few times: the
    // answers are compared once it is still, or two calls in a row would read two states of it (OP-R118).
    waitForStillLibrary();
    const auto page = server.browseTracks(0, 10, std::nullopt);
    ASSERT_EQ(page.total, 3);
    EXPECT_EQ(json(remote->browseTracks(0, 10, std::nullopt)), json(page));
    EXPECT_EQ(json(remote->searchTracks("song", 0, 10, page.revision)), json(server.searchTracks("song", 0, 10, page.revision)));
    EXPECT_EQ(json(remote->searchLibrary("Amy", 0, 10, std::nullopt)), json(server.searchLibrary("Amy", 0, 10, std::nullopt)));
    EXPECT_EQ(json(remote->browseAlbums(AlbumSort::Title, std::nullopt, 0, 10, std::nullopt)),
              json(server.browseAlbums(AlbumSort::Title, std::nullopt, 0, 10, std::nullopt)));
    const LibraryGroupFilter amy{LibraryGroupField::Artist, "Amy"};
    EXPECT_EQ(json(remote->browseAlbums(AlbumSort::Year, amy, 0, 10, std::nullopt)),
              json(server.browseAlbums(AlbumSort::Year, amy, 0, 10, std::nullopt)));
    const auto descending = server.browseAlbums(AlbumSort::Title, std::nullopt, 0, 10, std::nullopt, {}, true);
    EXPECT_NE(json(descending), json(server.browseAlbums(AlbumSort::Title, std::nullopt, 0, 10, std::nullopt)));
    EXPECT_EQ(json(remote->browseAlbums(AlbumSort::Title, std::nullopt, 0, 10, std::nullopt, {}, true)), json(descending));
    EXPECT_EQ(json(remote->albumInitials(AlbumSort::Title, {}, true)), json(server.albumInitials(AlbumSort::Title, {}, true)));
    EXPECT_TRUE(remote->serves("albumDescending"));
    EXPECT_TRUE(remote->serves("listenBrainz"));
    EXPECT_EQ(json(remote->browseGroups(LibraryGroupField::Artist, false, 0, 10, std::nullopt)),
              json(server.browseGroups(LibraryGroupField::Artist, false, 0, 10, std::nullopt)));
    EXPECT_EQ(json(remote->groupInitials(LibraryGroupField::Artist)), json(server.groupInitials(LibraryGroupField::Artist)));
    EXPECT_EQ(json(remote->albumInitials(AlbumSort::Title)), json(server.albumInitials(AlbumSort::Title)));
    EXPECT_EQ(json(remote->creditParts({"Amy", "Bea"})), json(server.creditParts({"Amy", "Bea"})));
    EXPECT_EQ(json(remote->browseTrackRows(TrackSort::Title, true, amy, 0, 10, std::nullopt)),
              json(server.browseTrackRows(TrackSort::Title, true, amy, 0, 10, std::nullopt)));
    const auto album = server.browseAlbums(AlbumSort::Title, std::nullopt, 0, 1, std::nullopt).albums.at(0).id;
    EXPECT_EQ(remote->albumPosition(AlbumSort::Title, std::nullopt, false, album),
              server.albumPosition(AlbumSort::Title, std::nullopt, false, album));
    EXPECT_EQ(remote->albumPosition(AlbumSort::Title, std::nullopt, false, album, {}, true),
              server.albumPosition(AlbumSort::Title, std::nullopt, false, album, {}, true));
    EXPECT_EQ(json(remote->artistPage(amy)), json(server.artistPage(amy)));
    EXPECT_EQ(json(remote->albumDetail(album)), json(server.albumDetail(album)));
    EXPECT_EQ(remote->albumTrackPaths({album}), server.albumTrackPaths({album}));
    EXPECT_EQ(json(remote->smartTracks(SmartList::RecentlyAdded, 0, 10, std::nullopt)),
              json(server.smartTracks(SmartList::RecentlyAdded, 0, 10, std::nullopt)));
    EXPECT_EQ(json(remote->playedMonths()), json(server.playedMonths()));
    EXPECT_EQ(json(remote->monthTracks("2026-12-01", 0, 10, std::nullopt)),
              json(server.monthTracks("2026-12-01", 0, 10, std::nullopt)));
    EXPECT_EQ(json(remote->browseFolder(std::nullopt)), json(server.browseFolder(std::nullopt)));
    EXPECT_EQ(json(remote->libraryRoots()), json(server.libraryRoots()));
    EXPECT_EQ(json(remote->libraryScanProgress()), json(server.libraryScanProgress()));
    EXPECT_EQ(json(remote->playStatistics({})), json(server.playStatistics({})));
    EXPECT_EQ(json(remote->fileDetails(page.tracks.at(0).path)), json(server.fileDetails(page.tracks.at(0).path)));
    EXPECT_EQ(json(remote->lyrics(page.tracks.at(0).path)), json(server.lyrics(page.tracks.at(0).path)));
    EXPECT_EQ(json(remote->dataRecovery()), json(server.dataRecovery()));

    // A change made through the API is the Server's own.
    PlaylistSource track;
    track.kind = PlaylistSource::Kind::Track;
    track.track = LibraryTrackKey{page.tracks.at(0).file};
    const auto created = remote->createPlaylist("Remote", {track});
    EXPECT_EQ(created.added, 1);
    EXPECT_EQ(json(remote->playlists()), json(server.playlists()));
    EXPECT_EQ(json(remote->playlistItems(created.playlist, 0, 10)), json(server.playlistItems(created.playlist, 0, 10)));
}

TEST_F(RemoteServerTest, ErrorsComeBackAsTheSameExceptions) {
    const auto page = remote->browseTracks(0, 10, std::nullopt);
    EXPECT_THROW(local->browseTracks(0, 10, page.revision + 7), LibraryRevisionChanged);
    EXPECT_THROW(remote->browseTracks(0, 10, page.revision + 7), LibraryRevisionChanged);
    EXPECT_THROW(remote->setArtistPicture("Amy", {1, 2, 3}), std::invalid_argument);
    CancellationToken cancelled;
    cancelled.cancel();
    EXPECT_THROW(remote->browseTracks(0, 10, std::nullopt, cancelled), std::runtime_error);
    EXPECT_TRUE(remote->connected()); // a call that failed leaves the connection open
}

TEST_F(RemoteServerTest, CommandsGoThroughAndEventsComeBack) {
    std::mutex mutex;
    std::condition_variable told;
    std::vector<Event> events;
    remote->setListener([&](const Event& event) {
        std::lock_guard lock(mutex);
        events.push_back(event);
        told.notify_all();
    });
    Command shuffle;
    shuffle.kind = CommandKind::SetShuffle;
    shuffle.shuffle = true;
    const auto stamp = remote->submit(shuffle);
    EXPECT_GT(stamp.id, 0u);
    std::unique_lock lock(mutex);
    EXPECT_TRUE(told.wait_for(lock, std::chrono::seconds(5), [&] {
        return std::ranges::any_of(events, [](const Event& e) { return e.snapshot.queue.shuffle; });
    }));
    lock.unlock();
    remote->waitIdle();
    waitForSameState();
    EXPECT_TRUE(local->snapshot().queue.shuffle);
    EXPECT_EQ(remote->hello()["server"]["name"], "Test PC");
}

// A queue's changes go out as what changed: a long queue arrives whole once, then as the entries that differ.
TEST_F(RemoteServerTest, AQueueArrivesWholeOnceAndThenAsWhatChanged) {
    const auto tracks = local->browseTracks(0, 10, std::nullopt).tracks;
    Command add;
    add.kind = CommandKind::QueueAdd;
    for (int i = 0; i < 2000; ++i) add.sources.emplace_back(tracks.at(size_t(i) % tracks.size()).path);
    local->submit(add);
    local->waitIdle();
    waitForSameState();
    EXPECT_EQ(remote->snapshot().queue.entries.size(), 2000u);
    Command one;
    one.kind = CommandKind::QueueAdd;
    one.sources.emplace_back(tracks.at(0).path);
    local->submit(one);
    local->waitIdle();
    waitForSameState();
    EXPECT_EQ(remote->snapshot().queue.entries.size(), 2001u);

    api::QueueEncoder encoder;
    api::QueueDecoder decoder;
    const auto full = toJson(local->snapshot());
    auto first = full;
    encoder.encode(first);
    auto same = full;
    encoder.encode(same);
    EXPECT_FALSE(same["zones"][0]["queue"].contains("entries"));
    EXPECT_TRUE(same["zones"][0]["queue"].contains("same"));
    decoder.decode(first);
    decoder.decode(same);
    EXPECT_EQ(same, full);
    auto shorter = full;
    shorter["zones"][0]["queue"]["entries"].erase(5);
    if (shorter.contains("queue")) shorter["queue"]["entries"].erase(5);
    const auto expected = shorter;
    encoder.encode(shorter);
    EXPECT_EQ(shorter["zones"][0]["queue"]["entries"].size(), 0u);
    EXPECT_EQ(shorter["zones"][0]["queue"]["keep"], json::array({5, 1995}));
    decoder.decode(shorter);
    EXPECT_EQ(shorter, expected);
    auto broken = json{{"zones", json::array({{{"id", "x"}, {"queue", {{"keep", {1, 1}}, {"entries", json::array()}}}}})}};
    EXPECT_THROW(api::QueueDecoder().decode(broken), std::invalid_argument);
}

namespace {

// A picture for the folder of the fixture's albums, its colour telling one from another, and the library scanned again
// until the Control point sees the change; the album's ID.
int64_t coverFolder(RemoteServer& remote, LocalServer& local, const std::filesystem::path& music, uint8_t colour) {
    std::vector<uint8_t> image = {'B', 'M', 70, 0, 0, 0, 0, 0,  0, 0, 54, 0, 0, 0, 40, 0, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0, 1,
                                  0,   24,  0,  0, 0, 0, 0, 16, 0, 0, 0,  0, 0, 0, 0,  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    image.resize(70, colour);
    const auto jpeg = squarePicture(image, 32 + colour % 16);
    const auto before = remote.browseAlbums(AlbumSort::Title, std::nullopt, 0, 10, std::nullopt).revision;
    std::ofstream(music / "cover.jpg", std::ios::binary)
        .write(reinterpret_cast<const char*>(jpeg.data()), std::streamsize(jpeg.size()));
    local.scanLibraryNow(std::nullopt);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto page = remote.browseAlbums(AlbumSort::Title, std::nullopt, 0, 10, std::nullopt);
        if (page.revision != before && local.libraryScanProgress().scans == 0) return page.albums.at(0).id;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    ADD_FAILURE() << "the library never changed";
    return 0;
}

} // namespace

// A cover shown again is read from the Control point's disk cache with no request, here with the Server's API gone
// (docs/Plan.md §17.8, TC-R06).
TEST_F(RemoteServerTest, ACoverShownAgainIsReadFromTheDiskCacheWithNoRequest) {
    const auto album = coverFolder(*remote, *local, dir / "music", 0x40);
    const auto first = remote->artwork({ArtworkKind::Album, album});
    ASSERT_TRUE(first);
    api.reset();
    std::optional<ArtworkReference> again;
    EXPECT_NO_THROW(again = remote->artwork({ArtworkKind::Album, album}));
    ASSERT_TRUE(again);
    EXPECT_EQ(again->path, first->path);
}

// What the Control point remembers holds while the library stays as it was: a cover changed is asked for again.
TEST_F(RemoteServerTest, ACoverChangedInTheLibraryIsAskedForAgain) {
    const auto album = coverFolder(*remote, *local, dir / "music", 0x40);
    const auto first = remote->artwork({ArtworkKind::Album, album});
    ASSERT_TRUE(first);
    coverFolder(*remote, *local, dir / "music", 0xC3);
    const auto changed = remote->artwork({ArtworkKind::Album, album});
    ASSERT_TRUE(changed);
    EXPECT_NE(changed->key, first->key);
}

// A cover another asker is writing at the same moment, as when an album row and the player bar show the same album, is
// still in its file for this one: the player bar of a Control point just paired stayed without its cover.
#if defined(_WIN32)
TEST_F(RemoteServerTest, ACoverAnotherAskerIsWritingAtOnceIsStillInItsFile) {
    coverFolder(*remote, *local, dir / "music", 0x40);
    const auto track = local->browseTracks(0, 1, std::nullopt).tracks.at(0).path;
    const auto first = remote->artwork({ArtworkKind::Track, 0, track});
    ASSERT_TRUE(first);
    std::filesystem::remove(first->path);
    const auto partial = first->path.parent_path() / camel::pathFromUtf8(first->key + ".part");
    const wil::unique_hfile writing(CreateFileW(partial.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(writing);
    const auto again = remote->artwork({ArtworkKind::Track, 0, track});
    ASSERT_TRUE(again);
    std::error_code ec;
    const auto size = std::filesystem::file_size(again->path, ec);
    EXPECT_FALSE(ec) << ec.message();
    EXPECT_GT(size, 0u);
}
#endif

// Several asking at once for one cover each read it as soon as they have its file, as the window does: a read while
// another asker still held the file it had just put in place found nothing, and so did the player bar now and then.
TEST_F(RemoteServerTest, ACoverAskedForAtOnceCanBeReadByEveryAsker) {
    coverFolder(*remote, *local, dir / "music", 0x40);
    const auto track = local->browseTracks(0, 1, std::nullopt).tracks.at(0).path;
    constexpr size_t kAskers = 16;
    for (int round = 0; round < 60; ++round) {
        std::filesystem::remove_all(dir / "cache");
        std::array<size_t, kAskers> read{};
        std::atomic<bool> go = false;
        std::vector<std::thread> askers;
        askers.reserve(kAskers);
        for (size_t i = 0; i < kAskers; ++i)
            askers.emplace_back([&, i] {
                while (!go) std::this_thread::yield();
                if (const auto reference = remote->artwork({ArtworkKind::Track, 0, track}))
                    read.at(i) = camel::readWholeFile(reference->path).value_or(std::string()).size();
            });
        go = true;
        for (auto& asker : askers) asker.join();
        for (size_t i = 0; i < kAskers; ++i) ASSERT_GT(read.at(i), 0u) << "round " << round << ", asker " << i;
    }
}

TEST_F(RemoteServerTest, FilesGoOverHttp) {
    EXPECT_FALSE(remote->artwork({ArtworkKind::Artist, 0, {}, "Nobody"}));
    // A 2x2 24-bit BMP.
    std::vector<uint8_t> image = {'B', 'M', 70, 0, 0, 0, 0, 0,  0, 0, 54, 0, 0, 0, 40, 0, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0, 1,
                                  0,   24,  0,  0, 0, 0, 0, 16, 0, 0, 0,  0, 0, 0, 0,  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    image.resize(70, 0x80);
    EXPECT_TRUE(remote->setArtistPicture("Amy", image).chosen);
    const auto picture = remote->artwork({ArtworkKind::Artist, 0, {}, "Amy"});
    ASSERT_TRUE(picture);
    EXPECT_TRUE(std::filesystem::file_size(picture->path) > 0);
    EXPECT_EQ(picture->path.parent_path(), dir / "cache");

    const auto tracks = local->browseTracks(0, 10, std::nullopt).tracks;
    const auto playlist = dir / "list.m3u8";
    std::ofstream(playlist) << "#EXTM3U\n" << tracks.at(1).path << "\n";
    const auto imported = remote->importPlaylist(playlist);
    EXPECT_EQ(imported.added, 1);
    const auto exported = dir / "out.m3u8";
    remote->exportPlaylist(imported.playlist, exported);
    std::ifstream in(exported);
    std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    auto name = std::filesystem::path(tracks.at(1).path).filename().string();
    for (auto* s : {&text, &name}) std::ranges::transform(*s, s->begin(), [](unsigned char c) { return char(std::tolower(c)); });
    EXPECT_NE(text.find(name), std::string::npos) << text;

    const auto bundle = dir / "bundle.zip";
    remote->writeDiagnosticBundle(bundle, false, "9.9.9");
    EXPECT_GT(std::filesystem::file_size(bundle), 100u);
}

TEST_F(RemoteServerTest, APlaylistFileKeepsItsNameAndTheServersPaths) {
    const auto tracks = local->browseTracks(0, 10, std::nullopt).tracks;
    const auto playlist = dir / "Evening list.m3u8";
    std::ofstream(playlist) << "#EXTM3U\n" << tracks.at(1).path << "\n";
    const auto imported = remote->importPlaylist(playlist);
    const auto lists = local->playlists();
    const auto kept = std::ranges::find(lists, imported.playlist, &PlaylistSummary::id);
    ASSERT_NE(kept, lists.end());
    EXPECT_EQ(kept->name, "Evening list");

    const auto exported = dir / "out.m3u8";
    remote->exportPlaylist(imported.playlist, exported);
    std::ifstream in(exported);
    std::vector<std::filesystem::path> files;
    for (std::string line; std::getline(in, line);) {
        while (line.ends_with('\r')) line.pop_back();
        if (!line.empty() && !line.starts_with('#')) files.push_back(camel::pathFromUtf8(line));
    }
    ASSERT_EQ(files.size(), 1U);
    EXPECT_TRUE(files.front().is_absolute()) << files.front();
    EXPECT_TRUE(std::filesystem::equivalent(files.front(), camel::pathFromUtf8(tracks.at(1).path)));
}

TEST_F(RemoteServerTest, ALostConnectionFailsTheCallsUnderWay) {
    std::atomic<bool> failed = false;
    std::thread calling([&] {
        try {
            for (;;) remote->browseTracks(0, 10, std::nullopt);
        } catch (const std::runtime_error&) {
            failed = true;
        }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    api.reset();
    calling.join();
    EXPECT_TRUE(failed);
    EXPECT_FALSE(remote->connected());
    try {
        remote->libraryRoots();
        ADD_FAILURE();
    } catch (const camel::ReasonedError& e) {
        EXPECT_EQ(e.reason, "lost");
    }
}

TEST_F(RemoteServerTest, APortAnotherProgramHoldsMovesToTheNext) {
    const camel::platform::Socket held = camel::platform::openTcp();
    ASSERT_FALSE(camel::platform::bindTo(held, {camel::platform::kAnyAddress, 0}));
    ASSERT_TRUE(camel::platform::listenAt(held, 1));
    ApiServer::Options options;
    options.port = camel::platform::boundTo(held).value_or(camel::platform::Endpoint{}).port;
    options.portsToTry = 5;
    ApiServer next(*local, options);
    EXPECT_GT(next.port(), options.port);
    EXPECT_LE(next.port(), options.port + 4);
    options.portsToTry = 1;
    EXPECT_THROW(ApiServer(*local, options), std::runtime_error);
    camel::platform::closeSocket(held);
}

// A 0.6.1 Server says nothing of reversing albums, so a Control point keeps that Server's order; a 0.6.1 Control point's
// call, without the direction, is answered in the usual order.
TEST_F(RemoteServerTest, AServerThatCannotReverseAlbumsKeepsItsOwnOrder) {
    ApiServer::Options options;
    options.port = 0;
    options.loopbackOnly = true;
    options.features = {};
    ApiServer older(*local, options);
    RemoteServer::Options to;
    to.host = "127.0.0.1";
    to.port = older.port();
    to.cache = dir / "cache-older";
    to.token = RemoteServer::pair("127.0.0.1", older.port(), "Test Control", "").token;
    EXPECT_FALSE(RemoteServer(to).serves("albumDescending"));

    const auto raw = rawConnection(api->port(), token);
    raw->send(R"({"id":7,"call":"browseAlbums","args":["title",null,0,10,null]})");
    const auto ascending = json(local->browseAlbums(AlbumSort::Title, std::nullopt, 0, 10, std::nullopt))["albums"];
    for (;;) {
        const auto reply = raw->read(1 << 26);
        ASSERT_TRUE(reply);
        const auto j = json::parse(*reply);
        if (j.value("id", json()) != 7) continue;
        EXPECT_EQ(j["result"]["albums"], ascending);
        break;
    }
}

// Messages that are not the API's close their own connection and harm nothing else.
TEST_F(RemoteServerTest, MalformedMessagesAreRefusedWithoutHarm) {
    for (const auto* message : {"not json", "[]", R"({"id":"x","call":"playlists"})", R"({"cancel":"x"})", R"({"call":"x"})"}) {
        const auto raw = rawConnection(api->port(), token);
        while (const auto pushed = raw->read(1 << 26))
            if (pushed->find("\"event\"") != std::string::npos) break;
        raw->send(message);
        std::optional<std::string> after;
        while ((after = raw->read(1 << 26))) {
        }
        EXPECT_FALSE(after) << message;
    }
    {
        // An unknown call and arguments that do not fit are answered as errors; the connection stays.
        const auto raw = rawConnection(api->port(), token);
        raw->send(R"({"id":1,"call":"noSuchCall","args":[]})");
        raw->send(R"({"id":2,"call":"browseTracks","args":["a"]})");
        int errors = 0;
        while (errors < 2) {
            const auto reply = raw->read(1 << 26);
            ASSERT_TRUE(reply);
            if (reply->find("invalidArgument") != std::string::npos) ++errors;
        }
    }
    {
        ApiSession session(*local, [](const std::string&) {}, json::object());
        EXPECT_THROW(session.receive("{"), std::invalid_argument);
        EXPECT_THROW(session.receive(R"({"id":1})"), std::invalid_argument);
        EXPECT_NO_THROW(session.receive(R"({"cancel":99})"));
    }
    // The other connection went on unharmed.
    EXPECT_EQ(remote->libraryRoots().size(), 1u);
    EXPECT_TRUE(remote->connected());
}

// TC-R02: without a paired device's token nothing is served, covers and uploads included; only pairing goes without.
TEST_F(RemoteServerTest, NothingIsServedBeforePairing) {
    EXPECT_THROW(connect("0123456789abcdef"), NotPaired);
    const camel::platform::Socket s = camel::platform::openTcp();
    ASSERT_EQ(camel::platform::connectWithin(s, camel::platform::Endpoint{camel::platform::kLoopbackAddress, api->port()},
                                             std::chrono::seconds(2)),
              camel::platform::Reach::Connected);
    camel::platform::setBlocking(s, true);
    remote::sendAll(s, "GET /artwork?kind=artist&name=Amy HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
    std::string rest;
    const auto head = remote::readHead(s, rest, 16384, std::chrono::seconds(2));
    camel::platform::closeSocket(s);
    ASSERT_TRUE(head);
    EXPECT_TRUE(head->starts_with("HTTP/1.1 401")) << *head;
    // A later device needs a code, which the paired one is shown.
    remote->requireCode(true);
    try {
        RemoteServer::pair("127.0.0.1", api->port(), "Laptop", "");
        FAIL() << "paired without a code";
    } catch (const PairingRefused& e) {
        EXPECT_EQ(e.code, "codeNeeded");
    }
    try {
        RemoteServer::pair("127.0.0.1", api->port(), "Test Control", remote->pairingCode());
        FAIL() << "paired under a name taken";
    } catch (const PairingRefused& e) {
        EXPECT_EQ(e.code, "nameTaken");
        EXPECT_EQ(e.suggestion, "Test Control (2)");
    }
    const auto laptop = RemoteServer::pair("127.0.0.1", api->port(), "Laptop", remote->pairingCode());
    EXPECT_TRUE(connect(laptop.token)->connected());
    EXPECT_EQ(remote->pairedDevices().size(), 2u);
}

// A revoked device's live connection closes at once and its token stops working; the Server's own window and any
// paired device may revoke.
TEST_F(RemoteServerTest, ARevokedDeviceIsCutOffAtOnce) {
    const auto laptop = RemoteServer::pair("127.0.0.1", api->port(), "Laptop", api->pairingCode());
    const auto other = connect(laptop.token);
    ASSERT_TRUE(other->connected());
    EXPECT_TRUE(remote->revokeDevice(laptop.device));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (other->connected() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_FALSE(other->connected());
    EXPECT_THROW(connect(laptop.token), NotPaired);
    EXPECT_TRUE(remote->connected());
    // The Server's own window revokes too.
    const auto tablet = RemoteServer::pair("127.0.0.1", api->port(), "Tablet", api->pairingCode());
    EXPECT_TRUE(api->revoke(tablet.device));
    EXPECT_THROW(connect(tablet.token), NotPaired);
}

// Reset owner from a Control point cuts every device off, itself among them, and the next to ask claims the Server.
TEST_F(RemoteServerTest, ResetOwnerFromAControlPointCutsItOffToo) {
    remote->resetOwner();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (remote->connected() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_FALSE(remote->connected());
    EXPECT_THROW(connect(token), NotPaired);
    const auto claim = RemoteServer::pair("127.0.0.1", api->port(), "Laptop", "");
    EXPECT_FALSE(claim.token.empty());
}

// Five wrong codes stop pairing for five minutes, and the paired devices are told.
TEST_F(RemoteServerTest, FiveWrongCodesStopPairingAndThePairedDevicesAreTold) {
    std::mutex mutex;
    std::condition_variable told;
    std::optional<json> notice;
    remote->setNoticeListener([&](const json& n) {
        std::lock_guard lock(mutex);
        notice = n;
        told.notify_all();
    });
    remote->requireCode(true);
    const auto code = remote->pairingCode();
    for (int i = 0; i < 5; ++i) EXPECT_THROW(RemoteServer::pair("127.0.0.1", api->port(), "Laptop", "000000"), PairingRefused);
    try {
        RemoteServer::pair("127.0.0.1", api->port(), "Laptop", code);
        FAIL() << "paired while pairing is stopped";
    } catch (const PairingRefused& e) {
        EXPECT_EQ(e.code, "stopped");
        EXPECT_GT(e.until, 0);
    }
    std::unique_lock lock(mutex);
    ASSERT_TRUE(told.wait_for(lock, std::chrono::seconds(5), [&] { return notice.has_value(); }));
    EXPECT_EQ((*notice)["kind"], "pairingStopped");
}

// A Control point keeps its own interface, hotkeys and role in its own settings.json, and the Server keeps its own;
// every other setting is the Server's (docs/Plan.md §17.8).
TEST_F(RemoteServerTest, AControlPointKeepsItsOwnInterfaceSettings) {
    const auto own = dir / "control" / "settings.json";
    std::filesystem::create_directories(own.parent_path());
    camel::Settings mine;
    mine.language = "zh-TW";
    mine.theme = camel::Theme::Black;
    mine.role = camel::Role::Control;
    mine.backend = camel::Backend::Asio; // this computer's own, left untouched
    camel::saveSettings(mine, own);
    RemoteServer::Options options;
    options.host = "127.0.0.1";
    options.port = api->port();
    options.cache = dir / "cache";
    options.token = token;
    options.ownSettings = own;
    const auto controlPoint = std::make_unique<RemoteServer>(options);

    auto shown = controlPoint->snapshot().settings;
    EXPECT_EQ(shown.language, "zh-TW");
    EXPECT_EQ(shown.theme, camel::Theme::Black);
    EXPECT_EQ(shown.role, camel::Role::Control);
    EXPECT_EQ(shown.backend, camel::Backend::Wasapi);

    shown.theme = camel::Theme::Light;
    shown.autoplay = false;
    Command command;
    command.kind = CommandKind::ApplySettings;
    command.settings = shown;
    controlPoint->submit(command);
    controlPoint->waitIdle();
    const auto server = local->snapshot().settings;
    EXPECT_EQ(server.theme, camel::Theme::System);
    EXPECT_EQ(server.language, "");
    EXPECT_EQ(server.role, camel::Role::Play);
    EXPECT_FALSE(server.autoplay);
    const auto kept = camel::loadSettings(own);
    EXPECT_EQ(kept.theme, camel::Theme::Light);
    EXPECT_EQ(kept.backend, camel::Backend::Asio);
    EXPECT_TRUE(kept.autoplay);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (controlPoint->snapshot().settings.autoplay && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_FALSE(controlPoint->snapshot().settings.autoplay);
    EXPECT_EQ(controlPoint->snapshot().settings.theme, camel::Theme::Light);
}

TEST_F(RemoteServerTest, AResetFromAControlPointGoesBackToTheServersOwnDefaults) {
    auto settings = remote->snapshot().settings;
    settings.autoplay = false;
    settings.language = "zh-TW";
    Command change;
    change.kind = CommandKind::ApplySettings;
    change.settings = settings;
    remote->submit(change);
    remote->waitIdle();
    ASSERT_FALSE(local->snapshot().settings.autoplay);

    Command reset;
    reset.kind = CommandKind::ApplySettings;
    reset.settings = settingsDto(camel::Settings{});
    reset.settings->backend = camel::Backend::Asio;
    reset.reset = true;
    remote->submit(reset);
    remote->waitIdle();
    const auto now = local->snapshot().settings;
    EXPECT_EQ(now.backend, camel::newSettings().backend);
    EXPECT_TRUE(now.autoplay);
    EXPECT_EQ(now.language, "zh-TW");
}

TEST_F(RemoteServerTest, AControlPointSavesTheQueueOfTheZoneItFollows) {
    auto settings = nativeSettings(local->snapshot().settings);
    settings.outputs = {
        {.backend = camel::Backend::Network, .id = "one", .name = "One", .enabled = true, .network = {.udn = "one"}},
        {.backend = camel::Backend::Network, .id = "two", .name = "Two", .enabled = true, .network = {.udn = "two"}}};
    settings.backend = camel::Backend::Network;
    settings.network.udn = "one";
    Command apply;
    apply.kind = CommandKind::ApplySettings;
    apply.settings = settingsDto(camel::fromJson(camel::toJson(settings)));
    local->submit(apply);
    const auto two = zoneId(camel::Backend::Network, "two");
    Command add;
    add.kind = CommandKind::QueueAdd;
    add.zone = two;
    add.sources = {TrackSource(camel::utf8Of(dir / "music" / "Amy-First.flac"))};
    local->submit(add);
    local->waitIdle();
    ASSERT_NE(local->snapshot().selectedZone, two);

    const auto own = dir / "control" / "settings.json";
    std::filesystem::create_directories(own.parent_path());
    camel::Settings mine;
    mine.role = camel::Role::Control;
    mine.followedZone = two;
    camel::saveSettings(mine, own);
    RemoteServer::Options options;
    options.host = "127.0.0.1";
    options.port = api->port();
    options.cache = dir / "cache";
    options.token = token;
    options.ownSettings = own;
    const auto controlPoint = std::make_unique<RemoteServer>(options);
    ASSERT_EQ(controlPoint->snapshot().selectedZone, two);
    ASSERT_EQ(controlPoint->snapshot().queue.entries.size(), 1u);
    const auto saved = controlPoint->saveQueueAsPlaylist("Shown");
    EXPECT_EQ(local->playlistItems(saved.playlist, 0, 10).items.size(), 1u);
}

// A Control point chooses music folders among the Server's, and sends the Server the files it chooses, which it reads
// back to show them; nothing else of the Server's computer is sent (docs/Plan.md §17.8).
TEST_F(RemoteServerTest, FoldersAndFilesGoThroughTheServer) {
    EXPECT_TRUE(local->filesHere());
    EXPECT_FALSE(remote->filesHere());
    const auto drives = remote->serverFolders("");
    EXPECT_EQ(drives, local->serverFolders(""));
#if defined(_WIN32)
    EXPECT_TRUE(std::ranges::any_of(drives, [](const ServerFolder& d) { return d.pathUtf8 == "C:\\"; }));
#else
    EXPECT_TRUE(std::ranges::any_of(drives, [](const ServerFolder& d) { return d.pathUtf8 == "/"; }));
#endif
    const auto here = camel::utf8Of(dir);
    const auto listed = remote->serverFolders(here);
    EXPECT_EQ(listed, local->serverFolders(here));
#if defined(_WIN32)
    EXPECT_TRUE(
        std::ranges::any_of(listed, [&](const ServerFolder& f) { return f.name == "music" && f.pathUtf8 == here + "\\music"; }));
    EXPECT_THROW(remote->serverFolders(here + "\\nowhere"), std::runtime_error);
#else
    EXPECT_TRUE(
        std::ranges::any_of(listed, [&](const ServerFolder& f) { return f.name == "music" && f.pathUtf8 == here + "/music"; }));
    EXPECT_THROW(remote->serverFolders(here + "/nowhere"), std::runtime_error);
#endif

    const auto chosen = dir / "control" / "room.wav";
    std::filesystem::create_directories(chosen.parent_path());
    std::ofstream(chosen, std::ios::binary) << "an impulse response";
    const auto kept = camel::pathFromUtf8(remote->keepFile(chosen));
    EXPECT_EQ(kept.parent_path(), dir / "data" / "uploads");
    EXPECT_TRUE(kept.filename().wstring().ends_with(L"room.wav"));
    const auto read = [](const std::filesystem::path& file) {
        std::ifstream in(file, std::ios::binary);
        return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    };
    EXPECT_EQ(read(kept), "an impulse response");
    EXPECT_EQ(read(remote->readableFile(camel::utf8Of(kept))), "an impulse response");
    EXPECT_EQ(local->readableFile(camel::utf8Of(kept)), kept);

    const auto track = camel::utf8Of(dir / "music" / "Amy-First.flac");
    EXPECT_THROW(remote->readableFile(track), std::runtime_error);
    const auto anotherOutputs = camel::utf8Of(dir / "music" / "Bea-Third.flac");
    auto withAnother = nativeSettings(local->snapshot().settings);
    camel::SavedOutput another;
    another.backend = camel::Backend::Wasapi;
    another.id = "another-dac";
    another.enabled = true;
    another.dsp.convolution.file = anotherOutputs;
    withAnother.outputs.push_back(another);
    Command addOutput;
    addOutput.kind = CommandKind::ApplySettings;
    addOutput.settings = settingsDto(camel::fromJson(camel::toJson(withAnother)));
    local->submit(addOutput);
    local->waitIdle();
    EXPECT_EQ(read(remote->readableFile(anotherOutputs)), read(camel::pathFromUtf8(anotherOutputs)));
    auto settings = local->snapshot().settings;
    settings.convolution.file = track;
    Command command;
    command.kind = CommandKind::ApplySettings;
    command.settings = settings;
    local->submit(command);
    local->waitIdle();
    EXPECT_EQ(read(remote->readableFile(track)), read(camel::pathFromUtf8(track)));

    EXPECT_EQ(remote->playerFirewallRule(), local->playerFirewallRule());
}

// A library rebuilt from a Control point is told to the others with its name (docs/Plan.md §17.8).
TEST_F(RemoteServerTest, ALibraryRebuildNamesTheControlPointThatAskedForIt) {
    remote->rereadLibrary();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (local->snapshot().notice.kind != "libraryRebuilt" && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const auto notice = local->snapshot().notice;
    EXPECT_EQ(notice.kind, "libraryRebuilt");
    EXPECT_EQ(notice.name, "Test Control");
    EXPECT_EQ(notice.device, remote->device());
}

namespace {

camel::platform::Socket connectTo(uint16_t port, int receiveBuffer = 0) {
    const camel::platform::Socket s = camel::platform::openTcp();
#if defined(_WIN32)
    if (receiveBuffer) setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&receiveBuffer), sizeof(receiveBuffer));
#else
    if (receiveBuffer) setsockopt(int(s), SOL_SOCKET, SO_RCVBUF, &receiveBuffer, sizeof(receiveBuffer));
#endif
    EXPECT_EQ(camel::platform::connectWithin(s, camel::platform::Endpoint{camel::platform::kLoopbackAddress, port},
                                             std::chrono::seconds(2)),
              camel::platform::Reach::Connected);
    camel::platform::setBlocking(s, true);
    return s;
}

// The head of the Server's answer to `request`, or nothing when it closed the connection without one.
std::optional<std::string> answerTo(uint16_t port, const std::string& request) {
    const camel::platform::Socket s = connectTo(port);
    remote::sendAll(s, request);
    std::string rest;
    auto head = remote::readHead(s, rest, 16384, std::chrono::seconds(5));
    camel::platform::closeSocket(s);
    return head;
}

constexpr const char* kKnowsTheMac = "x-camelplayer-backends: coreaudio\r\n";

std::string pairRequest(const std::string& body, const std::string& length = {}, const std::string& headers = kKnowsTheMac) {
    return "POST /pair HTTP/1.1\r\nHost: x\r\n" + headers +
           "Content-Type: application/json\r\nContent-Length: " + (length.empty() ? std::to_string(body.size()) : length) +
           "\r\nConnection: close\r\n\r\n" + body;
}

} // namespace

// A pairing request that is not one is answered 400, as any other malformed request is, not dropped (CR3-R02-04).
TEST_F(RemoteServerTest, AMalformedPairingRequestIsAnsweredWithBadRequest) {
    for (const auto& request : {pairRequest("not json"), pairRequest(R"({"code":"123456"})"), pairRequest(R"({"name":7})"),
                                pairRequest("{}", "99999999999999999999999"), pairRequest("\"\xff\""), pairRequest("\xff")}) {
        const auto head = answerTo(api->port(), request);
        ASSERT_TRUE(head) << request;
        EXPECT_TRUE(head->starts_with("HTTP/1.1 400")) << request << "\n" << *head;
    }
    EXPECT_TRUE(remote->connected());
}

TEST_F(RemoteServerTest, AComputerOfAnotherVersionIsRefusedBeforeItIsPaired) {
    ApiServer::Options options;
    options.port = 0;
    options.loopbackOnly = true;
    options.appVersion = "9.9.9";
    ApiServer unowned(*local, options);
    const auto speaking = [](uint32_t version) { return R"({"name":"Old","api":)" + std::to_string(version) + "}"; };
    for (const auto& request : {pairRequest(speaking(kApiOldest - 1)), pairRequest(speaking(kApiVersion + 1)),
                                pairRequest(R"({"name":"Old"})", {}, {})}) {
        const auto head = answerTo(unowned.port(), request);
        ASSERT_TRUE(head) << request;
        EXPECT_TRUE(head->starts_with("HTTP/1.1 426")) << request << "\n" << *head;
    }
    EXPECT_FALSE(RemoteServer::pair("127.0.0.1", unowned.port(), "First", "").token.empty()) << "it still has no owner";
    unowned.requireCode(true);
    const auto told = answerTo(unowned.port(), pairRequest(R"({"name":"Told no version"})"));
    ASSERT_TRUE(told);
    EXPECT_TRUE(told->starts_with("HTTP/1.1 403")) << *told;
}

// A computer without a code learns nothing of the paired devices: a name already paired is told only to one that may
// pair (CR3-R02-05).
TEST_F(RemoteServerTest, APairingWithoutACodeIsNotToldWhichNamesArePaired) {
    remote->requireCode(true);
    try {
        RemoteServer::pair("127.0.0.1", api->port(), "Test Control", "");
        FAIL() << "paired without a code";
    } catch (const PairingRefused& e) {
        EXPECT_EQ(e.code, "codeNeeded");
        EXPECT_TRUE(e.suggestion.empty());
    }
    try {
        RemoteServer::pair("127.0.0.1", api->port(), "Test Control", "000000");
        FAIL() << "paired with a wrong code";
    } catch (const PairingRefused& e) {
        EXPECT_EQ(e.code, "wrongCode");
    }
    const auto code = remote->pairingCode();
    try {
        RemoteServer::pair("127.0.0.1", api->port(), "Test Control", code);
        FAIL() << "paired under a name taken";
    } catch (const PairingRefused& e) {
        EXPECT_EQ(e.code, "nameTaken");
    }
    EXPECT_FALSE(RemoteServer::pair("127.0.0.1", api->port(), "Laptop", code).token.empty()) << "the code is still good";
}

TEST_F(RemoteServerTest, ACodeIsNeededOnlyWhileAPairedDeviceOrTheServerRequiresIt) {
    EXPECT_FALSE(remote->codeRequired());
    const auto laptop = connect(RemoteServer::pair("127.0.0.1", api->port(), "Laptop", "").token);
    laptop->requireCode(true);
    EXPECT_TRUE(api->codeRequired());
    EXPECT_TRUE(remote->codeRequired());
    EXPECT_THROW(RemoteServer::pair("127.0.0.1", api->port(), "Tablet", ""), PairingRefused);
    api->requireCode(false);
    EXPECT_FALSE(laptop->codeRequired());
    EXPECT_FALSE(RemoteServer::pair("127.0.0.1", api->port(), "Tablet", "").token.empty());
}

TEST_F(RemoteServerTest, AServerWithoutTheChoiceAlwaysNeedsACode) {
    ApiServer::Options options;
    options.port = 0;
    options.loopbackOnly = true;
    options.features = {};
    ApiServer older(*local, options);
    RemoteServer::Options with;
    with.host = "127.0.0.1";
    with.port = older.port();
    with.cache = dir / "cache";
    with.token = RemoteServer::pair("127.0.0.1", older.port(), "Study PC", "").token;
    RemoteServer control(with);
    EXPECT_FALSE(control.serves("pairingCodeChoice"));
    EXPECT_TRUE(control.codeRequired());
}

TEST_F(RemoteServerTest, AWebPageCannotPair) {
    const auto head =
        answerTo(api->port(), pairRequest(R"({"name":"Page"})", {}, std::string(kKnowsTheMac) + "Origin: http://x\r\n"));
    ASSERT_TRUE(head);
    EXPECT_TRUE(head->starts_with("HTTP/1.1 403")) << *head;
    EXPECT_EQ(remote->pairedDevices().size(), 1u);
}

// A playlist a Control point sends is imported and its upload removed, as an export and a diagnostic bundle are
// (CR3-R02-06).
TEST_F(RemoteServerTest, AnImportedPlaylistsUploadIsRemoved) {
    const auto tracks = local->browseTracks(0, 10, std::nullopt).tracks;
    const auto playlist = dir / "list.m3u8";
    std::ofstream(playlist) << "#EXTM3U\n" << tracks.at(0).path << "\n";
    EXPECT_EQ(remote->importPlaylist(playlist).added, 1);
    std::error_code error;
    for (const auto& left : std::filesystem::directory_iterator(dir / "data" / "uploads", error))
        ADD_FAILURE() << "left in the uploads: " << left.path().filename().string();
}

TEST_F(RemoteServerTest, ACallThatOutlivesItsConnectionHoldsUpNoOther) {
    std::promise<void> asked, go;
    ApiServer::Options options;
    options.port = 0;
    options.loopbackOnly = true;
    options.calls = [&](const std::string& call, const json&) -> std::optional<ApiSession::Answer> {
        if (call != "slow") return std::nullopt;
        asked.set_value();
        go.get_future().wait();
        return ApiSession::Answer{nullptr, {}};
    };
    ApiServer slow(*local, options);
    const auto device = RemoteServer::pair("127.0.0.1", slow.port(), "Test Control", "").token;
    auto raw = rawConnection(slow.port(), device);
    raw->send(R"({"id":1,"call":"slow"})");
    asked.get_future().wait();
    raw.reset();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (slow.connections() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(slow.connections(), 0U);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    rawConnection(slow.port(), device);
    go.set_value();
}

size_t closedAmong(const std::vector<camel::platform::Socket>& sockets, size_t awaited) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    size_t closed = 0;
    do {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        closed = size_t(std::ranges::count_if(sockets, [](const camel::platform::Socket s) {
            char byte = 0;
            return camel::platform::readableWithin(s, std::chrono::microseconds::zero()) &&
                   camel::platform::receiveSome(s, &byte, 1) <= 0;
        }));
    } while (closed < awaited && std::chrono::steady_clock::now() < until);
    return closed;
}

bool connectsWithin(std::chrono::seconds limit, const std::function<bool()>& connects) {
    const auto until = std::chrono::steady_clock::now() + limit;
    for (;;) {
        try {
            return connects();
        } catch (const std::runtime_error&) {
            if (std::chrono::steady_clock::now() > until) throw;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
}

TEST_F(RemoteServerTest, ConnectionsThatSayNothingAreLimited) {
    std::vector<camel::platform::Socket> idle;
    idle.reserve(100);
    for (int i = 0; i < 100; ++i) idle.push_back(connectTo(api->port()));
    EXPECT_GE(closedAmong(idle, 60), 60U) << "idle connections the Server closed at once";
    for (const camel::platform::Socket s : idle) camel::platform::closeSocket(s);
    EXPECT_TRUE(connectsWithin(std::chrono::seconds(8), [&] { return connect()->connected(); }));
    EXPECT_TRUE(remote->connected());
}

TEST_F(RemoteServerTest, PairingRequestsWithoutTheirBodyAreLimited) {
    std::vector<camel::platform::Socket> idle;
    idle.reserve(100);
    for (int i = 0; i < 100; ++i) {
        idle.push_back(connectTo(api->port()));
        camel::platform::sendSome(idle.back(), "POST /pair HTTP/1.1\r\nHost: x\r\nContent-Length: 100\r\n\r\n");
    }
    EXPECT_GE(closedAmong(idle, 60), 60U);
    for (const camel::platform::Socket s : idle) camel::platform::closeSocket(s);
    EXPECT_TRUE(connectsWithin(std::chrono::seconds(8), [&] { return connect()->connected(); }));
}

// A pairing notice to a Control point that stopped reading holds up neither the Server's commands nor its other
// connections: the notice is not sent under the lock the Server's events take (CR3-R02-01).
TEST_F(RemoteServerTest, APairingNoticeToAControlPointThatStoppedReadingHoldsUpNoCommand) {
    const camel::platform::Socket stalled = connectTo(api->port(), 1024);
    remote::sendAll(stalled, "GET /api HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                             "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n"
                             "Authorization: Bearer " +
                                 token + "\r\n\r\n");
    // Large queues come and go until the Server's sends to it stand still.
    const auto tracks = local->browseTracks(0, 10, std::nullopt).tracks;
    Command add;
    add.kind = CommandKind::QueueAdd;
    for (int i = 0; i < 2000; ++i) add.sources.emplace_back(tracks.at(size_t(i) % tracks.size()).path);
    Command clear;
    clear.kind = CommandKind::QueueClear;
    for (int i = 0; i < 30; ++i) {
        local->submit(add);
        local->waitIdle();
        local->submit(clear);
        local->waitIdle();
    }
    local->waitIdle();
    auto pairing = std::async(std::launch::async, [&] {
        for (int i = 0; i < 5; ++i) {
            try {
                RemoteServer::pair("127.0.0.1", api->port(), "Laptop", "000000", {}, std::chrono::seconds(30));
            } catch (const std::exception&) {
            }
        }
    });
    std::this_thread::sleep_for(std::chrono::seconds(2));
    auto command = std::async(std::launch::async, [&] {
        Command stop;
        stop.kind = CommandKind::Stop;
        local->submit(stop);
        local->waitIdle();
    });
    const bool done = command.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
    camel::platform::closeSocket(stalled);
    command.get();
    pairing.get();
    EXPECT_TRUE(done) << "a command waited on the notice";
}

TEST_F(RemoteServerTest, CallsWithoutEndFromAControlPointThatStoppedReadingHoldUpNoCommand) {
    const camel::platform::Socket stalled = connectTo(api->port(), 1024);
    remote::sendAll(stalled, "GET /api HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                             "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n"
                             "Authorization: Bearer " +
                                 token + "\r\n\r\n");
    const auto tracks = local->browseTracks(0, 10, std::nullopt).tracks;
    Command add;
    add.kind = CommandKind::QueueAdd;
    for (int i = 0; i < 2000; ++i) add.sources.emplace_back(tracks.at(size_t(i) % tracks.size()).path);
    Command clear;
    clear.kind = CommandKind::QueueClear;
    for (int i = 0; i < 30; ++i) {
        local->submit(add);
        local->waitIdle();
        local->submit(clear);
        local->waitIdle();
    }
    for (int id = 1; id <= 40; ++id)
        remote::sendAll(stalled, websocket::encodeFrame(websocket::Opcode::Text, json{{"id", id}, {"call", "playlists"}}.dump(),
                                                        std::array<uint8_t, 4>{1, 2, 3, 4}));
    std::this_thread::sleep_for(std::chrono::seconds(1));
    auto command = std::async(std::launch::async, [&] {
        for (int i = 0; i < 2; ++i) {
            Command stop;
            stop.kind = CommandKind::Stop;
            local->submit(stop);
            local->waitIdle();
        }
    });
    const bool done = command.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
    camel::platform::closeSocket(stalled);
    command.get();
    EXPECT_TRUE(done) << "a command waited on the answer";
}

TEST_F(RemoteServerTest, AMessageNestedWithoutEndClosesItsConnectionOnly) {
    const auto raw = rawConnection(api->port(), token);
    raw->send(R"({"id":1,"call":"playlists","args":)" + std::string(200000, '[') + std::string(200000, ']') + "}");
    while (raw->read(1 << 26)) {
    }
    EXPECT_TRUE(remote->connected());
    EXPECT_NO_THROW(remote->playlists());
}

TEST_F(RemoteServerTest, AControlPointThatDoesNotKnowCoreAudioIsToldItNeedsAnUpdate) {
    const auto hello = json::parse(rawConnection(api->port(), token)->read(1 << 26).value()).at("hello");
    EXPECT_GT(hello["api"]["min"], kApiVersion);
    EXPECT_EQ(remote->hello()["api"]["min"], kApiOldest);
}

TEST_F(RemoteServerTest, ADeviceRevokedWhileItConnectsIsCutOffToo) {
    for (int i = 0; i < 200; ++i) {
        const auto laptop = RemoteServer::pair("127.0.0.1", api->port(), "Laptop", api->pairingCode());
        const camel::platform::Socket s = connectTo(api->port());
        remote::sendAll(s, "GET /api HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                           "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n"
                           "Authorization: Bearer " +
                               laptop.token + "\r\n\r\n");
        const auto then = std::chrono::steady_clock::now() + std::chrono::microseconds(i * 2);
        while (std::chrono::steady_clock::now() < then) {
        }
        EXPECT_TRUE(api->revoke(laptop.device));
        std::string rest;
        const auto head = remote::readHead(s, rest, 16384, std::chrono::seconds(2));
        if (head && head->starts_with("HTTP/1.1 101")) {
            remote::Connection raw(s, true, rest);
            const auto ended = std::async(std::launch::async, [&] {
                while (raw.read(1 << 26)) {
                }
            });
            const bool cutOff = ended.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
            raw.shut();
            ASSERT_TRUE(cutOff) << i;
        } else {
            camel::platform::closeSocket(s);
        }
    }
}

#if defined(_WIN32)
TEST_F(RemoteServerTest, AFileThatCannotBeWrittenHereIsToldAndLeavesTheEarlierOne) {
    const auto read = [](const std::filesystem::path& file) {
        std::ifstream in(file, std::ios::binary);
        return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    };
    const auto list = dir / "list.m3u8";
    std::ofstream(list, std::ios::binary) << "#EXTM3U\n" << camel::utf8Of(dir / "music" / "Amy-First.flac") << "\n";
    const auto playlist = remote->importPlaylist(list).playlist;
    const auto exported = dir / "exported.m3u8";
    remote->exportPlaylist(playlist, exported);
    const auto earlier = read(exported);
    ASSERT_FALSE(earlier.empty());
    const auto bundle = dir / "bundle.zip";
    std::ofstream(bundle, std::ios::binary) << "earlier";
    {
        const testutil::UnwritableFile target(exported), partial(std::filesystem::path(exported).concat(L".part"));
        EXPECT_THROW(remote->exportPlaylist(playlist, exported), std::runtime_error);
        const testutil::UnwritableFile zip(bundle), partialZip(std::filesystem::path(bundle).concat(L".part"));
        EXPECT_THROW(remote->writeDiagnosticBundle(bundle, false, "0.0.0"), std::runtime_error);
    }
    EXPECT_EQ(read(exported), earlier);
    EXPECT_EQ(read(bundle), "earlier");

    const auto chosen = dir / "control" / "room.wav";
    std::filesystem::create_directories(chosen.parent_path());
    std::ofstream(chosen, std::ios::binary) << "an impulse response";
    const auto kept = remote->keepFile(chosen);
    const auto name = camel::utf8Of(camel::pathFromUtf8(kept).filename());
    const auto files = dir / "cache" / "files";
    std::filesystem::create_directories(files);
    {
        const testutil::UnwritableFile partial(
            files / camel::pathFromUtf8(std::to_string(std::hash<std::string>{}(kept)) + "-" + name + ".part"));
        EXPECT_THROW(remote->readableFile(kept), std::runtime_error);
    }
    EXPECT_EQ(read(remote->readableFile(kept)), "an impulse response");
}
#endif

TEST_F(RemoteServerTest, WhatADeviceSendsAfterItIsRevokedIsNotTaken) {
    const auto laptop = RemoteServer::pair("127.0.0.1", api->port(), "Laptop", api->pairingCode());
    const auto before = local->playlists().size();
    const camel::platform::Socket s = connectTo(api->port());
    remote::sendAll(s, "POST /playlist?name=a.m3u8 HTTP/1.1\r\nHost: x\r\nContent-Length: 8\r\nAuthorization: Bearer " +
                           laptop.token + "\r\nConnection: close\r\n\r\n#EXT");
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    ASSERT_TRUE(api->revoke(laptop.device));
    remote::sendAll(s, "M3U\n");
    std::string rest;
    const auto head = remote::readHead(s, rest, 16384, std::chrono::seconds(5));
    camel::platform::closeSocket(s);
    ASSERT_TRUE(head);
    EXPECT_TRUE(head->starts_with("HTTP/1.1 401")) << *head;
    EXPECT_EQ(local->playlists().size(), before);
}

#if !defined(_WIN32)
TEST_F(RemoteServerTest, AnUploadThatCannotBeKeptIsRefused) {
    const auto uploads = dir / "data" / "uploads";
    std::filesystem::create_directories(uploads);
    std::filesystem::permissions(uploads, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
    for (const auto* path : {"/upload?name=room.wav", "/playlist?name=a.m3u8"}) {
        const auto head = answerTo(api->port(), "POST " + std::string(path) +
                                                    " HTTP/1.1\r\nHost: x\r\nContent-Length: 4\r\nAuthorization: Bearer " +
                                                    token + "\r\nConnection: close\r\n\r\nabcd");
        ASSERT_TRUE(head);
        EXPECT_TRUE(head->starts_with("HTTP/1.1 500")) << *head;
    }
    std::filesystem::permissions(uploads, std::filesystem::perms::owner_all);
}

TEST_F(RemoteServerTest, AnAnswerThatIsNoServersLeavesNoConnectionOpen) {
    const auto listener = camel::platform::openTcp();
    ASSERT_FALSE(camel::platform::bindTo(listener, {camel::platform::kLoopbackAddress, 0}));
    ASSERT_TRUE(camel::platform::listenAt(listener, 8));
    std::thread stranger([&] {
        for (;;) {
            const auto client = camel::platform::acceptFrom(listener);
            if (client == camel::platform::kNoSocket) return;
            std::string rest;
            remote::readHead(client, rest, 16384, std::chrono::seconds(1));
            remote::sendAll(client, "garbage\r\n\r\n");
            camel::platform::closeSocket(client);
        }
    });
    const auto open = [] {
        int count = 0;
        struct stat info{};
        for (int fd = 0; fd < 1024; ++fd) count += fstat(fd, &info) == 0 && S_ISSOCK(info.st_mode);
        return count;
    };
    RemoteServer::Options options;
    options.host = "127.0.0.1";
    options.port = camel::platform::boundTo(listener)->port;
    options.token = token;
    const int before = open();
    for (int i = 0; i < 20; ++i) {
        EXPECT_THROW(RemoteServer::pair(options.host, options.port, "Laptop", ""), std::exception);
        EXPECT_THROW(RemoteServer{options}, std::exception);
    }
    EXPECT_LT(open(), before + 10);
    camel::platform::closeSocket(listener);
    stranger.join();
}

TEST_F(RemoteServerTest, AGreetingThatCannotBeReadIsNotKept) {
    const auto port = api->port();
    const auto greeting = remote->hello();
    api.reset();
    const auto listener = camel::platform::openTcp();
    camel::platform::claimPortAlone(listener);
    ASSERT_FALSE(camel::platform::bindTo(listener, {camel::platform::kLoopbackAddress, port}));
    ASSERT_TRUE(camel::platform::listenAt(listener, 8));
    const auto client = camel::platform::acceptFrom(listener);
    std::string rest;
    const auto head = remote::readHead(client, rest, 16384, std::chrono::seconds(2));
    ASSERT_TRUE(head);
    const auto key = websocket::parseHead(*head).header("sec-websocket-key");
    remote::sendAll(client,
                    "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                    "Sec-WebSocket-Accept: " +
                        websocket::acceptKey(key) + "\r\n\r\n" +
                        websocket::encodeFrame(websocket::Opcode::Text, R"({"hello":{"server":1,"api":{"min":1,"max":2}}})"));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    EXPECT_EQ(remote->hello(), greeting);
    camel::platform::closeSocket(client);
    camel::platform::closeSocket(listener);
}
#endif

TEST_F(RemoteServerTest, AServerFallenSilentIsGivenUpAndAnIdleOneKept) {
    using namespace std::chrono_literals;
    const camel::platform::Socket listener = camel::platform::openTcp();
    ASSERT_FALSE(camel::platform::bindTo(listener, {camel::platform::kLoopbackAddress, 0}));
    ASSERT_TRUE(camel::platform::listenAt(listener, 1));
    const auto port = camel::platform::boundTo(listener)->port;
    const camel::platform::Socket s = camel::platform::openTcp();
    ASSERT_EQ(camel::platform::connectWithin(s, camel::platform::Endpoint{camel::platform::kLoopbackAddress, port}, 2s),
              camel::platform::Reach::Connected);
    camel::platform::setBlocking(s, true);
    const auto silent = camel::platform::acceptFrom(listener);
    remote::Connection connection(s, true);
    auto ended = std::async(std::launch::async, [&] { return connection.read(1024).has_value(); });
    EXPECT_EQ(ended.wait_for(20s), std::future_status::ready);
    connection.shut();
    EXPECT_FALSE(ended.get());
    camel::platform::closeSocket(silent);
    camel::platform::closeSocket(listener);
    EXPECT_TRUE(remote->connected());
}

TEST_F(RemoteServerTest, APauseOverALongQueueIsSeenAtOnce) {
    remote.reset();
    api.reset();
    local->shutdown();
    camel::audio::CaptureOptions capture;
    capture.file = dir / "capture.raw";
    capture.realtime = true;
    camel::Settings settings;
    settings.autoplay = false;
    local = std::make_unique<LocalServer>(settings, std::filesystem::path{},
                                          [capture](const camel::Settings&) { return createCaptureOutput(capture); });
    ApiServer::Options options;
    options.port = 0;
    options.loopbackOnly = true;
    options.uploads = dir / "uploads";
    api = std::make_unique<ApiServer>(*local, options);
    token.clear();
    remote = connect();
    Command load;
    load.kind = CommandKind::QueueReplace;
    const auto file = camel::utf8Of(testutil::generatedFile({"long-queue", 44100, 16, 2, 120.0}));
    for (int i = 0; i < 50'000; ++i) load.sources.emplace_back(file);
    local->submit(load);
    local->waitIdle();
    const auto seen = [&](PlaybackState state) {
        const auto start = std::chrono::steady_clock::now();
        while (remote->snapshot().playback.state != state && std::chrono::steady_clock::now() - start < std::chrono::seconds(20))
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    };
    seen(PlaybackState::Playing);
    std::this_thread::sleep_for(std::chrono::seconds(2));
    std::vector<double> times;
    for (int i = 0; i < 20; ++i) {
        Command command;
        command.kind = i % 2 ? CommandKind::Play : CommandKind::Pause;
        remote->submit(command);
        times.push_back(seen(i % 2 ? PlaybackState::Playing : PlaybackState::Paused));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }
    std::ranges::sort(times);
    RecordProperty("median_ms", std::to_string(times[times.size() / 2]));
    RecordProperty("most_ms", std::to_string(times.back()));
    EXPECT_LT(times[times.size() / 2], 200.0 * testutil::kSlowdown) << "most " << times.back();
}
