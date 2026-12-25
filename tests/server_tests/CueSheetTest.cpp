// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <chrono>
#include <fstream>
#include <thread>

#include <taglib/flacfile.h>
#include <taglib/tpropertymap.h>

#include "Common/TrackPart.h"
#include "Common/platform/Paths.h"
#include "DsdFixture.h"
#include "Engine/SamplePacker.h"
#include "Engine/decode/FormatProbe.h"
#include "Engine/decode/IDecoder.h"
#include "LameFixture.h"
#include "OutputBridge/CaptureOutput.h"
#include "Server/Library/CueSheet.h"
#include "Server/Library/FileDetails.h"
#include "Server/Library/LegacyText.h"
#include "Server/Library/LibraryIdentity.h"
#include "Server/Library/LibraryScanner.h"
#include "Server/Library/LibraryViews.h"
#include "Server/Library/PlayStatistics.h"
#include "Server/Library/Playlists.h"
#include "Server/Playback/LocalServer.h"
#include "TestUtil.h"

using namespace camel;
using namespace camel::audio;
using namespace camel::server;
namespace fs = std::filesystem;

// An album without a tag is named after its folder, "Album", as the library keys it.
#if defined(_WIN32)
const std::string kFolderAlbum = "album";
#else
const std::string kFolderAlbum = "Album";
#endif

namespace {

std::vector<int32_t> samplesOf(const fs::path& path, size_t block = 1000) {
    const auto decoder = openDecoder(path);
    const auto channels = decoder->info().channels;
    std::vector<int32_t> out, buffer(block * channels);
    while (const auto got = decoder->read(buffer.data(), block))
        out.insert(out.end(), buffer.begin(), buffer.begin() + ptrdiff_t(got * channels));
    return out;
}

constexpr const char* kSheet = "REM GENRE \"Alternative Rock\"\r\n"
                               "REM DATE 1998\r\n"
                               "REM COMMENT \"a ripper\"\r\n"
                               "REM REPLAYGAIN_ALBUM_GAIN -7.25 dB\r\n"
                               "PERFORMER \"The Band\"\r\n"
                               "TITLE \"The \"Best\" Album\"\r\n"
                               "FILE \"one.flac\" WAVE\r\n"
                               "  TRACK 01 AUDIO\r\n"
                               "    TITLE \"First song\"\r\n"
                               "    REM REPLAYGAIN_TRACK_GAIN -6.50 dB\r\n"
                               "    INDEX 01 00:00:00\r\n"
                               "  TRACK 02 AUDIO\r\n"
                               "    TITLE \"Second song\"\r\n"
                               "    PERFORMER \"A Guest\"\r\n"
                               "    SONGWRITER \"A Writer\"\r\n"
                               "    INDEX 00 00:00:50\r\n"
                               "    INDEX 01 00:00:60\r\n"
                               "  TRACK 03 AUDIO\r\n"
                               "    TITLE Unquoted title\r\n"
                               "    INDEX 01 00:01:15\r\n";
// The tracks' starts in the 2 s of testFile("16-44.1k").
constexpr uint64_t kSecond = uint64_t{60} * 588, kThird = uint64_t{90} * 588, kEnd = 88200;

TEST(CueSheet, TracksAlbumValuesAndRemarksAreRead) {
    const auto sheet = parseCue(kSheet);
    EXPECT_EQ(sheet.files, std::vector<std::string>{"one.flac"});
    EXPECT_EQ(sheet.tags, (CueTags{{"GENRE", "Alternative Rock"},
                                   {"DATE", "1998"},
                                   {"REPLAYGAIN_ALBUM_GAIN", "-7.25 dB"},
                                   {"ALBUMARTIST", "The Band"},
                                   {"ALBUM", "The \"Best\" Album"}}));
    ASSERT_EQ(sheet.tracks.size(), 3u);
    EXPECT_EQ(sheet.tracks[0].tags, (CueTags{{"TITLE", "First song"}, {"REPLAYGAIN_TRACK_GAIN", "-6.50 dB"}}));
    EXPECT_EQ(sheet.tracks[1].tags, (CueTags{{"TITLE", "Second song"}, {"ARTIST", "A Guest"}, {"COMPOSER", "A Writer"}}));
    EXPECT_EQ(sheet.tracks[2].tags, (CueTags{{"TITLE", "Unquoted title"}}));
    // A pregap held in the file is the end of the track before.
    const auto parts = cueParts(sheet, 0, 44100, kEnd);
    ASSERT_EQ(parts.size(), 3u);
    EXPECT_EQ(parts[0].first, 0u);
    EXPECT_EQ(parts[0].end, kSecond);
    EXPECT_EQ(parts[1].first, kSecond);
    EXPECT_EQ(parts[1].end, kThird);
    EXPECT_FALSE(parts[2].end);
    EXPECT_TRUE(cueParts(sheet, 0, 44100, kThird).empty()) << "a sheet of a longer file";
    EXPECT_EQ(cueParts(sheet, 0, 96000, 192000)[1].first, 76800u);
}

TEST(CueSheet, ASheetOfSeveralFilesKeepsEachTrackWithItsFirstIndex) {
    // As Exact Audio Copy writes gaps appended to the track before: track 2 starts in the second file.
    const auto sheet = parseCue("FILE \"1.wav\" WAVE\n TRACK 01 AUDIO\n  INDEX 01 00:00:00\n"
                                " TRACK 02 AUDIO\n  TITLE \"Two\"\n  INDEX 00 00:01:00\n"
                                "FILE 2 more.wav WAVE\n  INDEX 01 00:00:00\n TRACK 03 AUDIO\n  INDEX 01 00:01:00\n"
                                " TRACK 04 MODE1/2352\n  INDEX 01 00:01:30\n");
    EXPECT_EQ(sheet.files, (std::vector<std::string>{"1.wav", "2 more.wav"}));
    ASSERT_EQ(sheet.tracks.size(), 4u);
    EXPECT_EQ(sheet.tracks[1].file, 1u);
    EXPECT_EQ(sheet.tracks[1].tags, (CueTags{{"TITLE", "Two"}}));
    EXPECT_EQ(cueParts(sheet, 0, 44100, 88200).size(), 1u);
    const auto second = cueParts(sheet, 1, 44100, 88200); // the data track ends the one before and is none itself
    ASSERT_EQ(second.size(), 2u);
    EXPECT_EQ(second[1].end, 44100u + 30 * 588);
}

TEST(CueSheet, TextThatIsNoSheetGivesNoTracks) {
    for (const char* text : {"", "FILE", "TRACK 01 AUDIO\nINDEX 01 00:00:00", "FILE \"a\" WAVE\nTRACK x AUDIO\nINDEX 01 00:00:00",
                             "FILE \"a\" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:99:00", "FILE \"a\" WAVE\nTRACK 01 AUDIO\nINDEX 01"})
        EXPECT_TRUE(parseCue(text).tracks.empty()) << text;
    EXPECT_TRUE(cueTextOfFlacBlock(std::vector<uint8_t>(395)).empty());
    std::vector<uint8_t> cut(396);
    cut[395] = 9;
    EXPECT_TRUE(cueTextOfFlacBlock(cut).empty());
}

TEST(CueSheet, EveryEncodingIsRead) {
    const std::string utf8 =
        "PERFORMER \"\xE5\x91\xA8\xE6\x9D\xB0\xE5\x80\xAB\"\nTITLE \"\xE4\xB8\x83\xE9\x87\x8C\xE9\xA6\x99\"\n"
        "FILE \"a.wav\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"\xE6\x88\x91\xE7\x9A\x84\xE5\x9C\xB0\xE7\x9B\xA4\"\n"
        "    INDEX 01 00:00:00\n"
        "REM COMMENT "
        "\"\xE9\x80\x99\xE6\x98\xAF\xE4\xB8\x80\xE5\xBC\xB5\xE5\xBE\x88\xE5\xA5\xBD\xE8\x81\xBD\xE7\x9A\x84\xE5\xB0\x88\xE8\xBC"
        "\xAF\xE5\xA4\xA7\xE5\xAE\xB6\xE9\x83\xBD\xE5\x96\x9C\xE6\xAD\xA1\"\n";
    const std::string big5 = "PERFORMER \"\xA9\x50\xAA\x4E\xAD\xDB\"\nTITLE \"\xA4\x43\xA8\xBD\xAD\xBB\"\n"
                             "FILE \"a.wav\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"\xA7\xDA\xAA\xBA\xA6\x61\xBD\x4C\"\n"
                             "    INDEX 01 00:00:00\n"
                             "REM COMMENT "
                             "\"\xB3\x6F\xAC\x4F\xA4\x40\xB1\x69\xAB\xDC\xA6\x6E\xC5\xA5\xAA\xBA\xB1\x4D\xBF\xE8\xA4\x6A\xAE\x61"
                             "\xB3\xA3\xB3\xDF\xC5\x77\"\n"; // ten characters are too few to tell by
    std::string utf16 = "\xFF\xFE", utf16Big = "\xFE\xFF";
    for (const wchar_t c : fs::path(reinterpret_cast<const char8_t*>(utf8.c_str())).wstring()) {
        utf16 += {char(c & 0xff), char(c >> 8)};
        utf16Big += {char(c >> 8), char(c & 0xff)};
    }
    for (const auto& bytes : {utf8, "\xEF\xBB\xBF" + utf8, big5, utf16, utf16Big}) {
        const auto sheet = parseCue(utf8FromText(bytes));
        ASSERT_EQ(sheet.tracks.size(), 1u);
        EXPECT_EQ(sheet.tags.at("ALBUMARTIST"), "\xE5\x91\xA8\xE6\x9D\xB0\xE5\x80\xAB");
        EXPECT_EQ(sheet.tags.at("ALBUM"), "\xE4\xB8\x83\xE9\x87\x8C\xE9\xA6\x99");
        EXPECT_EQ(sheet.tracks[0].tags.at("TITLE"), "\xE6\x88\x91\xE7\x9A\x84\xE5\x9C\xB0\xE7\x9B\xA4");
    }
}

TEST(TrackPart, APathNamesAPartOfAFileAndNothingElse) {
    const fs::path file = fs::path("music") / "Album.flac";
    for (const TrackPart& part : {TrackPart{file, 3, 264600, 529200, 13230000}, TrackPart{file, 100, 0, std::nullopt, 0}}) {
        const auto back = trackPart(part.path());
        ASSERT_TRUE(back);
        EXPECT_EQ(back->file, file);
        EXPECT_EQ(back->number, part.number);
        EXPECT_EQ(back->first, part.first);
        EXPECT_EQ(back->end, part.end);
        EXPECT_EQ(back->fileFrames, part.fileFrames);
        EXPECT_EQ(audioFileOf(part.path()), file);
    }
    for (const char* name : {"#1 hit.flac", "#03", "#03@5-4~9", "#03@5-9", "#03@5-9~9x", "03@5-9~9", "#00@5-9~9"})
        EXPECT_FALSE(trackPart(fs::path("music") / name)) << name;
    EXPECT_EQ(audioFileOf(file), file);
}

// Each part is exactly its stretch of the file, whatever decodes it, and so is what follows a seek in it.
TEST(TrackPart, PartsDecodeAsTheirStretchOfTheFile) {
    const auto dir = testutil::tempDir();
    const auto flac = testutil::testFile("16-44.1k");
    dsdfixture::writeFile(dir / "part.dsf", dsdfixture::dsf(dsdfixture::rawDsd(40000, 2), {}));
    testutil::writeMp3(dir / "part-vbr.mp3", samplesOf(flac), 44100, 16, 2, true, true);
    for (const auto& file : {flac, dir / "part-vbr.mp3", testutil::fixtureFile("aac.m4a"),
                             testutil::fixtureFile("alac-16-44.1k.m4a"), testutil::fixtureFile("dts-cd.wav"), dir / "part.dsf"}) {
        SCOPED_TRACE(file.filename().string());
        const auto whole = samplesOf(file);
        const auto channels = openDecoder(file)->info().channels;
        const uint64_t frames = whole.size() / channels, first = frames / 5 + 1, second = frames / 2 + 3;
        std::vector<int32_t> joined;
        for (const TrackPart& part : {TrackPart{file, 1, 0, first, frames}, TrackPart{file, 2, first, second, frames},
                                      TrackPart{file, 3, second, std::nullopt, frames}}) {
            EXPECT_EQ(probeFormat(part.path()), probeFormat(file));
            const auto samples = samplesOf(part.path(), 777);
            joined.insert(joined.end(), samples.begin(), samples.end());
        }
        EXPECT_TRUE(joined == whole) << joined.size() << " of " << whole.size();
        const auto part = openDecoder(TrackPart{file, 2, first, second, frames}.path());
        EXPECT_EQ(part->info().totalFrames, second - first);
        EXPECT_FALSE(part->info().md5);
        part->seek(1234);
        std::vector<int32_t> after(size_t(500) * channels);
        size_t got = 0;
        while (got < 500) {
            const auto read = part->read(after.data() + got * channels, 500 - got);
            ASSERT_GT(read, 0u);
            got += read;
        }
        EXPECT_TRUE(std::equal(after.begin(), after.end(), whole.begin() + ptrdiff_t((first + 1234) * channels)));
        EXPECT_THROW(part->seek(second - first), Error);
    }
}

class CueLibraryTest : public ::testing::Test {
protected:
    fs::path dir, album;
    std::unique_ptr<LibraryStore> store;
    std::unique_ptr<LibraryScanner> scanner;
    std::unique_ptr<LocalServer> server;
    int64_t root = 0;

    void SetUp() override {
        dir = testutil::tempDir() / "cue" / ::testing::UnitTest::GetInstance()->current_test_info()->name();
        fs::remove_all(dir);
        album = dir / "music" / "Album";
        fs::create_directories(album);
        store = std::make_unique<LibraryStore>(dir / "db");
        scanner = std::make_unique<LibraryScanner>(*store);
        root = scanner->addRoot(dir / "music");
    }
    void TearDown() override { server.reset(); }

    fs::path audio(const char* name = "one.flac", const TagLib::PropertyMap& tags = {}) {
        const auto file = album / name;
        fs::copy_file(testutil::testFile("16-44.1k"), file, fs::copy_options::overwrite_existing);
        if (!tags.isEmpty()) {
            TagLib::FLAC::File flac(file.c_str());
            flac.setProperties(tags);
            EXPECT_TRUE(flac.save());
        }
        return file;
    }
    void sheet(std::string_view text, const char* name = "disc.cue") const {
        std::ofstream(album / name, std::ios::binary) << text;
    }
    void scan() {
        const auto report = scanner->scan(root);
        ASSERT_TRUE(report.complete);
        EXPECT_TRUE(report.diagnostics.empty()) << report.diagnostics.front();
    }
    int64_t value(const std::string& sql) const { return store->openReader().scalar(sql).value_or(-1); }
    // "number title | artist | album | length" of each track, in order.
    std::vector<std::string> tracks() const {
        auto db = store->openReader();
        auto rows =
            db.prepare("SELECT t.track_number||' '||t.title||' | '||t.artist||' | '||a.title||' | '||t.total_frames FROM "
                       "tracks t JOIN files f ON f.id=t.file_id LEFT JOIN albums a ON a.id=t.album_id WHERE f.available=1 "
                       "ORDER BY coalesce(f.parent_id,f.id),t.track_number");
        std::vector<std::string> out;
        while (rows.step()) out.push_back(rows.text(0));
        return out;
    }
    static std::vector<std::string> cut() {
        return {"1 First song | The Band | The \"Best\" Album | 35280", "2 Second song | A Guest | The \"Best\" Album | 17640",
                "3 Unquoted title | The Band | The \"Best\" Album | 35280"};
    }
    std::vector<int64_t> parts() const {
        auto db = store->openReader();
        auto rows = db.prepare("SELECT id FROM files WHERE parent_id IS NOT NULL AND available=1 ORDER BY subsong");
        std::vector<int64_t> out;
        while (rows.step()) out.push_back(rows.integer(0));
        return out;
    }
    void serve() {
        CaptureOptions options;
        options.file = dir / "capture.raw";
        options.accepts = [](const DeviceFormat& f) { return f.type == SampleType::Int32; };
        options.realtime = true;
        Settings settings;
        settings.autoplay = false;
        server = std::make_unique<LocalServer>(settings, dir / "db" / "settings.json",
                                               [options](const Settings&) { return createCaptureOutput(options); });
        server->waitIdle();
    }
    Snapshot send(Command command) const {
        server->submit(std::move(command));
        server->waitIdle();
        return server->snapshot();
    }
    static Command command(CommandKind kind) {
        Command c;
        c.kind = kind;
        return c;
    }
    static bool waitFor(const std::function<bool()>& check) {
        for (int i = 0; i < 1500; ++i) {
            if (check()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }
};

TEST_F(CueLibraryTest, ASheetCutsItsFileAndTheWholeFileComesBackWithoutIt) {
    audio("one.flac", [] {
        TagLib::PropertyMap tags;
        tags.insert("TITLE", TagLib::StringList("The whole"));
        tags.insert("ARTIST", TagLib::StringList("Someone"));
        return tags;
    }());
    sheet(kSheet);
    scan();
    EXPECT_EQ(tracks(), cut());
    EXPECT_EQ(value("SELECT COUNT(*) FROM tracks"), 3);
    EXPECT_EQ(value("SELECT COUNT(*) FROM albums"), 1);
    EXPECT_EQ(value("SELECT MIN(year) FROM tracks"), 1998);
    EXPECT_EQ(value("SELECT COUNT(*) FROM tracks WHERE rg_album_gain=-7.25 AND genre='Alternative Rock'"), 3);
    EXPECT_EQ(value("SELECT COUNT(*) FROM tracks WHERE rg_track_gain=-6.5"), 1);
    EXPECT_EQ(value("SELECT COUNT(*) FROM tracks WHERE composer='A Writer'"), 1);
    const auto ids = parts();
    const auto health = libraryHealth(*store, 10);
    EXPECT_EQ(health.unreadableCount, 0);

    auto db = store->openReader();
    const auto spelled = libraryStoredPath(db, ids[1]);
    ASSERT_TRUE(spelled);
    EXPECT_EQ(audioFileOf(pathFromUtf8(*spelled)).filename(), "one.flac");
    EXPECT_EQ(*spelled, libraryDisplayPath(utf8Of(spelledLibraryPath(pathFromUtf8(*spelled)))));
    std::vector<std::string> names;
    for (const auto& row : browseFolder(*store, value("SELECT folder_id FROM files WHERE parent_id IS NOT NULL")).tracks)
        names.push_back(row.name);
    EXPECT_EQ(names, (std::vector<std::string>{"one.flac #01", "one.flac #02", "one.flac #03"}));
    const auto details = readFileDetails(*spelled, &db);
    EXPECT_EQ(pathFromUtf8(details.path).filename(), "one.flac");
    EXPECT_EQ(details.problem, FileDetails::Problem::None);
    EXPECT_EQ(details.frames, 17640u);
    EXPECT_EQ(details.lengthMs, 400u);

    // A scan of nothing new changes nothing, and reading every tag again keeps the tracks.
    const auto settled = store->fileChanges();
    scan();
    scan();
    EXPECT_EQ(store->fileChanges(), settled);
    requestMetadataReread(*store);
    scan();
    EXPECT_EQ(tracks(), cut());
    EXPECT_EQ(parts(), ids);

    // A corrected sheet keeps the tracks it still has.
    std::string fixed(kSheet);
    fixed.replace(fixed.find("First song"), 10, "First song, corrected");
    fixed.erase(fixed.find("  TRACK 03"));
    sheet(fixed);
    scan();
    EXPECT_EQ(tracks(), (std::vector<std::string>{"1 First song, corrected | The Band | The \"Best\" Album | 35280",
                                                  "2 Second song | A Guest | The \"Best\" Album | 52920"}));
    EXPECT_EQ(parts(), (std::vector<int64_t>{ids[0], ids[1]}));

    fs::remove(album / "disc.cue");
    scan();
    EXPECT_EQ(tracks(), std::vector<std::string>{"0 The whole | Someone | " + kFolderAlbum + " | 88200"});
    EXPECT_TRUE(parts().empty());
}

// A new version reads again the files an earlier one refused, which have no track either.
TEST_F(CueLibraryTest, AFileCutStaysCutInANewVersion) {
    audio();
    sheet(kSheet);
    scan();
    ASSERT_EQ(tracks(), cut());
    store
        ->write([](sqlite::Database& db) {
            db.exec("UPDATE app_state SET value='0.0.1' WHERE key LIKE 'library_refused_read:%'");
        })
        .get();
    scan();
    EXPECT_EQ(tracks(), cut());
}

// As a version before 0.7.0 left it: one track of ten minutes or more, its own sheet not looked for.
TEST_F(CueLibraryTest, AFileWithASheetOfItsOwnIsCutByTheFirstScanOfANewVersion) {
    TagLib::PropertyMap tags;
    tags.insert("CUESHEET",
                TagLib::StringList("FILE \"one.flac\" WAVE\nTRACK 01 AUDIO\nTITLE \"Own one\"\nINDEX 01 00:00:00\n"
                                   "TRACK 02 AUDIO\nTITLE \"Own two\"\nINDEX 01 00:01:00\n"));
    tags.insert("ALBUM", TagLib::StringList("Tagged album"));
    tags.insert("ARTIST", TagLib::StringList("Tagged artist"));
    const std::vector<std::string> own{"1 Own one | Tagged artist | Tagged album | 44100",
                                       "2 Own two | Tagged artist | Tagged album | 44100"};
    const auto file = audio();
    scan();
    ASSERT_EQ(tracks().size(), 1u);
    const auto written = fs::last_write_time(file);
    audio("one.flac", tags);
    fs::last_write_time(file, written);
    const auto version = library::fileVersion(file);
    store
        ->write([&](sqlite::Database& db) {
            db.prepare("UPDATE files SET size=?,mtime=? WHERE kind='audio'").bind(1, version.size).bind(2, version.mtime).run();
            db.exec("UPDATE tracks SET total_frames=600*sample_rate");
            db.exec("UPDATE app_state SET value='0.0.1' WHERE key LIKE 'library_refused_read:%'");
        })
        .get();
    scan();
    EXPECT_EQ(tracks(), own);
}

TEST_F(CueLibraryTest, TracksFollowTheirFileAndGoWithIt) {
    audio();
    sheet(kSheet);
    scan();
    const auto ids = parts();
    const auto file = value("SELECT id FROM files WHERE kind='audio' AND parent_id IS NULL");
    fs::rename(album, dir / "music" / "Moved");
    scan();
    EXPECT_EQ(parts(), ids);
    EXPECT_EQ(value("SELECT COUNT(*) FROM files c JOIN files p ON p.id=c.parent_id WHERE c.available=1 AND "
                    "c.folder_id=p.folder_id AND substr(c.path,1,length(p.path))=p.path AND p.id=" +
                    std::to_string(file)),
              3);
    EXPECT_EQ(tracks(), cut());
    fs::rename(dir / "music" / "Moved" / "one.flac", dir / "one.flac");
    scan();
    EXPECT_TRUE(parts().empty());
    EXPECT_TRUE(tracks().empty());
    fs::rename(dir / "one.flac", dir / "music" / "Moved" / "one.flac");
    scan();
    EXPECT_EQ(parts(), ids);
    EXPECT_EQ(tracks(), cut());
    fs::remove(dir / "music" / "Moved" / "one.flac");
    scan();
    store->write([](sqlite::Database& db) { db.exec("UPDATE files SET missing_since=1 WHERE available=0"); }).get();
    scan();
    EXPECT_EQ(value("SELECT COUNT(*) FROM files WHERE kind='audio'"), 0);
    EXPECT_EQ(value("SELECT COUNT(*) FROM tracks"), 0);
}

TEST_F(CueLibraryTest, AnExternalSheetComesBeforeTheFilesOwn) {
    TagLib::PropertyMap tags;
    tags.insert("CUESHEET",
                TagLib::StringList("FILE \"another name.ape\" WAVE\nTRACK 01 AUDIO\nTITLE \"Own one\"\nINDEX 01 00:00:00\n"
                                   "TRACK 02 AUDIO\nTITLE \"Own two\"\nINDEX 01 00:01:00\n"));
    tags.insert("ALBUM", TagLib::StringList("Tagged album"));
    tags.insert("ARTIST", TagLib::StringList("Tagged artist"));
    audio("one.flac", tags);
    sheet(kSheet);
    scan();
    EXPECT_EQ(tracks(), cut());
    fs::remove(album / "disc.cue");
    scan();
    EXPECT_EQ(tracks(), (std::vector<std::string>{"1 Own one | Tagged artist | Tagged album | 44100",
                                                  "2 Own two | Tagged artist | Tagged album | 44100"}));
    // One that does not fit the file leaves it whole, and says so only by that.
    std::string longer(kSheet);
    longer.replace(longer.rfind("00:01:15"), 8, "50:01:15");
    sheet(longer);
    scan();
    EXPECT_EQ(tracks(), std::vector<std::string>{"0  | Tagged artist | Tagged album | 88200"});
}

TEST_F(CueLibraryTest, AFlacsCueSheetBlockIsRead) {
    const auto file = audio();
    std::ifstream input(file, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)), {});
    input.close();
    size_t at = 4;
    for (bool last = false; !last;) {
        last = (bytes[at] & 0x80) != 0;
        bytes[at] &= 0x7f;
        at += 4 + ((size_t(bytes[at + 1]) << 16) | (size_t(bytes[at + 2]) << 8) | bytes[at + 3]);
    }
    std::vector<uint8_t> cue(396);
    cue[395] = 3;
    const auto number = [&](uint64_t value) {
        for (int i = 7; i >= 0; --i) cue.push_back(uint8_t(value >> (i * 8)));
    };
    const auto track = [&](uint64_t offset, uint8_t n, uint64_t index) {
        number(offset);
        cue.push_back(n);
        cue.insert(cue.end(), 26, 0);
        cue.push_back(n == 170 ? 0 : 1);
        if (n == 170) return;
        number(index);
        cue.push_back(1);
        cue.insert(cue.end(), 3, 0);
    };
    track(0, 1, 0);
    track(44000, 2, 100);
    track(88200, 170, 0);
    std::vector<uint8_t> block{0x85, uint8_t(cue.size() >> 16), uint8_t(cue.size() >> 8), uint8_t(cue.size())};
    block.insert(block.end(), cue.begin(), cue.end());
    bytes.insert(bytes.begin() + ptrdiff_t(at), block.begin(), block.end());
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    scan();
    EXPECT_EQ(tracks(), (std::vector<std::string>{"1 Track 01 |  | " + kFolderAlbum + " | 44100",
                                                  "2 Track 02 |  | " + kFolderAlbum + " | 44100"}));
}

TEST_F(CueLibraryTest, ASheetOfSeveralFilesCutsEachThatHoldsSeveral) {
    TagLib::PropertyMap tags;
    tags.insert("TITLE", TagLib::StringList("Tagged"));
    audio("tagged.flac", tags);
    audio("untagged.flac");
    audio("side b.flac");
    sheet("TITLE \"Set\"\nPERFORMER \"P\"\n"
          "FILE \"tagged.wav\" WAVE\nTRACK 01 AUDIO\nTITLE \"One\"\nINDEX 01 00:00:00\n"
          "FILE \"untagged.wav\" WAVE\nTRACK 02 AUDIO\nTITLE \"Two\"\nINDEX 01 00:00:00\n"
          "FILE \"C:\\rips\\SIDE B.flac\" WAVE\nTRACK 03 AUDIO\nTITLE \"Three\"\nINDEX 01 00:00:00\n"
          "TRACK 04 AUDIO\nTITLE \"Four\"\nINDEX 01 00:01:00\n");
    scan();
    auto got = tracks();
    std::ranges::sort(got);
    EXPECT_EQ(got, (std::vector<std::string>{"0 Tagged |  | " + kFolderAlbum + " | 88200", "2 Two | P | Set | 88200",
                                             "3 Three | P | Set | 44100", "4 Four | P | Set | 44100"}));
}

// A Mac's disks keep a name's accents apart from their letters where a program wrote them so.
TEST_F(CueLibraryTest, ASheetNamesItsFilesWhateverTheirComposition) {
    audio("cafe\xCC\x81 1.flac");
    audio("cafe\xCC\x81 2.flac");
    const std::string tracks = "TRACK 01 AUDIO\nTITLE \"One\"\nINDEX 01 00:00:00\nTRACK 02 AUDIO\nTITLE \"Two\"\nINDEX 01 00:01:00\n";
    sheet("FILE \"caf\xC3\xA9 1.flac\" WAVE\n" + tracks + "FILE \"caf\xC3\xA9 2.flac\" WAVE\n" + tracks);
    scan();
    EXPECT_EQ(parts().size(), 4u);
}

// As a library of an earlier version is after its upgrade: the file was one track, played, loved and listed.
TEST_F(CueLibraryTest, AFileCutLaterPassesItsPlacesAndFavoritesOnAndKeepsItsPlays) {
    audio();
    fs::copy_file(testutil::testFile("24-96k"), album / "other.flac");
    scan();
    const auto file = value("SELECT id FROM files WHERE path LIKE '%one.flac'"),
               other = value("SELECT id FROM files WHERE path LIKE '%other.flac'");
    const PlaylistEntry one{LibraryTrackKey{file}, "one"}, two{LibraryTrackKey{other}, "other"};
    const auto list = savePlaylist(*store, "List", {one, two, one, two}).playlist;
    store
        ->write([&](sqlite::Database& db) {
            db.prepare("INSERT INTO stats(file_id,play_count,favorite,favorite_at) VALUES(?,7,1,123)").bind(1, file).run();
            db.prepare("INSERT INTO play_events(file_id,started,utc_offset,heard_ms,counted) VALUES(?,1,0,2000,1)")
                .bind(1, file)
                .run();
        })
        .get();
    serve();
    Command queue = command(CommandKind::QueueReplace);
    for (const char* name : {"other.flac", "one.flac", "other.flac"}) queue.sources.emplace_back(utf8Of(album / name));
    send(queue);
    send(command(CommandKind::Stop));

    sheet(kSheet);
    scan();
    const auto ids = parts();
    ASSERT_EQ(ids.size(), 3u);
    std::vector<int64_t> listed, positions;
    for (const auto& item : playlistItems(*store, list, 0, 100).items) {
        listed.push_back(item.track->file);
        positions.push_back(item.position);
        EXPECT_TRUE(item.available);
    }
    EXPECT_EQ(listed, (std::vector<int64_t>{ids[0], ids[1], ids[2], other, ids[0], ids[1], ids[2], other}));
    EXPECT_EQ(positions, (std::vector<int64_t>{0, 1, 2, 3, 4, 5, 6, 7}));
    EXPECT_EQ(value("SELECT COUNT(*) FROM stats s JOIN files f ON f.id=s.file_id WHERE f.parent_id IS NOT NULL AND s.favorite=1 "
                    "AND s.favorite_at=123 AND s.play_count=0"),
              3);
    EXPECT_EQ(value("SELECT play_count FROM stats WHERE favorite=0 AND file_id=" + std::to_string(file)), 7);
    EXPECT_EQ(value("SELECT COUNT(*) FROM play_events WHERE file_id=" + std::to_string(file)), 1);

    ASSERT_TRUE(waitFor([&] { return server->snapshot().queue.entries.size() == 5; }));
    const auto titles = [&] {
        std::vector<std::string> out;
        for (const auto& entry : server->snapshot().queue.entries) out.push_back(entry.title);
        return out;
    };
    const std::vector<std::string> expected{"", "First song", "Second song", "Unquoted title", ""};
    EXPECT_EQ(titles(), expected);
    EXPECT_TRUE(server->snapshot().queue.entries[2].favorite);

    // An exported list comes back with its tracks, and one that names the whole file with all of them.
    exportPlaylistFile(*store, list, dir / "List.m3u8");
    const auto back = importPlaylistFile(*store, dir / "List.m3u8").playlist;
    const auto items = playlistItems(*store, back, 0, 100).items;
    ASSERT_EQ(items.size(), 8u);
    EXPECT_EQ(items[1].track->file, ids[1]);
    std::ofstream(dir / "whole.m3u8") << utf8Of(album / "one.flac") << "\n";
    EXPECT_EQ(playlistItems(*store, importPlaylistFile(*store, dir / "whole.m3u8").playlist, 0, 100).total, 3);

    server.reset();
    serve();
    ASSERT_TRUE(waitFor([&] { return titles() == expected; }));
}

// A whole file left in its middle goes on in the track that holds that place.
TEST_F(CueLibraryTest, ARestoredWholeFileGoesOnInItsTrack) {
    audio();
    scan();
    serve();
    Command queue = command(CommandKind::QueueReplace);
    queue.sources.emplace_back(utf8Of(album / "one.flac"));
    send(queue);
    send(command(CommandKind::Pause));
    Command seek = command(CommandKind::Seek);
    seek.frame = kSecond + 1000;
    ASSERT_EQ(send(seek).playback.position, kSecond + 1000);
    server.reset();
    sheet(kSheet);
    scan();
    serve();
    const auto s = server->snapshot();
    ASSERT_EQ(s.queue.entries.size(), 3u);
    EXPECT_EQ(s.queueEntryId, s.queue.entries[1].id);
    EXPECT_EQ(s.playback.position, 1000u);
    EXPECT_EQ(s.playback.total, kThird - kSecond);
    EXPECT_EQ(s.playback.state, PlaybackState::Paused);
    send(command(CommandKind::Play));
    EXPECT_TRUE(waitFor([&] { return server->snapshot().playback.state == PlaybackState::Stopped; }));
    EXPECT_FALSE(server->snapshot().playback.error);
}

TEST_F(CueLibraryTest, TracksOfOneFilePlayGaplessAndSeekWithinTheirOwn) {
    audio();
    sheet(kSheet);
    scan();
    serve();
    Command seek = command(CommandKind::Seek);
    Command load = command(CommandKind::QueueReplace);
    auto db = store->openReader();
    load.sources.emplace_back(*libraryStoredPath(db, parts()[1]));
    send(load);
    send(command(CommandKind::Pause));
    seek.frame = 5000;
    auto s = send(seek);
    EXPECT_EQ(s.playback.position, 5000u);
    EXPECT_EQ(s.playback.total, kThird - kSecond);
    EXPECT_EQ(audioFileOf(pathFromUtf8(s.playback.pathUtf8)).filename(), "one.flac");

    // The whole file, as the Finder would open it, plays as its tracks: one stream, every sample of it.
    Command open = command(CommandKind::OpenAndPlay);
    open.source.emplace(utf8Of(album / "one.flac"));
    s = send(open);
    EXPECT_EQ(s.queue.entries.size(), 3u);
    EXPECT_TRUE(waitFor([&] {
        const auto now = server->snapshot();
        return now.queueEntryId == now.queue.entries.back().id && now.playback.state == PlaybackState::Stopped;
    }));
    EXPECT_FALSE(server->snapshot().playback.error);
    EXPECT_TRUE(waitFor([&] { return value("SELECT COUNT(*) FROM play_events") >= 3; }));
    EXPECT_EQ(value("SELECT COUNT(DISTINCT file_id) FROM play_events WHERE counted=1"), 3);
    server.reset();
    std::ifstream in(dir / "capture.raw", std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
    const auto expected = samplesOf(album / "one.flac");
    ASSERT_EQ(bytes.size(), expected.size() * 4);
    std::vector<int32_t> played(expected.size());
    unpackSamples(bytes.data(), played.size(), 16, SampleType::Int32, played.data());
    EXPECT_TRUE(played == expected);
}

} // namespace

#if defined(_WIN32)
TEST_F(CueLibraryTest, AFileOpenedThroughAJunctionPlaysAsItsTracks) {
    audio();
    sheet(kSheet);
    scan();
    serve();
    const auto link = dir / "link";
    ASSERT_EQ(_wsystem((L"cmd /c mklink /J \"" + link.wstring() + L"\" \"" + album.wstring() + L"\" >nul").c_str()), 0);
    Command open = command(CommandKind::OpenAndPlay);
    open.source.emplace(utf8Of(link / "one.flac"));
    const auto s = send(open);
    EXPECT_FALSE(s.commandError);
    ASSERT_EQ(s.queue.entries.size(), 3u);
    EXPECT_EQ(s.queueEntryId, s.queue.entries.front().id);
    EXPECT_EQ(s.playback.state, PlaybackState::Playing);
    server.reset();
    std::error_code error;
    fs::remove(link, error);
}
#endif
