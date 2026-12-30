// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#include <gtest/gtest.h>
#if defined(_WIN32)
#include <wincodec.h>
#include <winioctl.h>
#include <wrl/client.h>
#endif
#include <taglib/aifffile.h>
#include <taglib/apefile.h>
#include <taglib/apetag.h>
#include <taglib/dsffile.h>
#include <taglib/flacfile.h>
#include <taglib/flacpicture.h>
#include <taglib/mpegfile.h>
#include <taglib/tpropertymap.h>
#include <taglib/tvariant.h>
#include <taglib/wavfile.h>
#include <taglib/xiphcomment.h>
#include <webp/encode.h>
#include <fstream>
#include <future>
#include "Server/Artwork/ArtworkCache.h"
#include "Server/Library/LibraryScanner.h"
#include "Server/Playback/LocalServer.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Pictures.h"
#include "Tools/testaudio/TestAudio.h"
#include "DsdFixture.h"
#include "LameFixture.h"
#include "TestUtil.h"

using namespace camel::server;
namespace {
using Path = std::filesystem::path;
ArtworkCandidate bitmap(unsigned width = 800, unsigned height = 400, uint8_t color = 70) {
    ArtworkCandidate image;
    auto& b = image.bytes;
    const unsigned stride = (width * 3 + 3) & ~3u;
    b.resize(54 + size_t(stride) * height, color);
    std::fill_n(b.begin(), 54, uint8_t(0));
    auto put = [&](size_t offset, unsigned value) {
        for (size_t i = 0; i < 4; ++i) b[offset + i] = uint8_t(value >> (i * 8));
    };
    b[0] = 'B';
    b[1] = 'M';
    put(2, unsigned(b.size()));
    put(10, 54);
    put(14, 40);
    put(18, width);
    put(22, height);
    b[26] = 1;
    b[28] = 24;
    return image;
}
void save(const Path& file, const ArtworkCandidate& image) {
    std::ofstream output(file, std::ios::binary);
    output.write(reinterpret_cast<const char*>(image.bytes.data()), std::streamsize(image.bytes.size()));
}
#if defined(_WIN32)
std::pair<unsigned, unsigned> dimensions(const Path& file) {
    using Microsoft::WRL::ComPtr;
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) return {};
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)))
        return {};
    ComPtr<IWICBitmapFrameDecode> frame;
    decoder->GetFrame(0, &frame);
    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    frame.Reset();
    decoder.Reset();
    factory.Reset();
    if (SUCCEEDED(hr)) CoUninitialize();
    return {w, h};
}
// Holds a batch oplock on a file: another program's open of it waits until this lets go, as a read from a storage that
// does not answer does.
class HeldOpen {
public:
    explicit HeldOpen(const Path& file)
        : handle_(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr)) {
        overlapped_.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        granted_ = handle_ != INVALID_HANDLE_VALUE &&
                   !DeviceIoControl(handle_, FSCTL_REQUEST_BATCH_OPLOCK, nullptr, 0, nullptr, 0, nullptr, &overlapped_) &&
                   GetLastError() == ERROR_IO_PENDING;
    }
    ~HeldOpen() {
        release();
        CloseHandle(overlapped_.hEvent);
    }
    HeldOpen(const HeldOpen&) = delete;
    HeldOpen& operator=(const HeldOpen&) = delete;
    bool granted() const { return granted_; }
    bool asked() const { return WaitForSingleObject(overlapped_.hEvent, 0) == WAIT_OBJECT_0; } // another open came
    void release() {
        if (handle_ == INVALID_HANDLE_VALUE) return;
        CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
        WaitForSingleObject(overlapped_.hEvent, 5000);
    }

private:
    HANDLE handle_;
    OVERLAPPED overlapped_{};
    bool granted_ = false;
};

void embedPicture(const Path& file, const ArtworkCandidate& image) {
    TagLib::FLAC::File tags(file.c_str());
    auto* picture = new TagLib::FLAC::Picture;
    picture->setType(TagLib::FLAC::Picture::FrontCover);
    picture->setMimeType("image/bmp");
    picture->setData(TagLib::ByteVector(reinterpret_cast<const char*>(image.bytes.data()), unsigned(image.bytes.size())));
    tags.addPicture(picture);
    tags.save();
}
#else
std::pair<unsigned, unsigned> dimensions(const Path& file) {
    std::ifstream in(file, std::ios::binary);
    const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
    const auto picture = camel::platform::Picture::ofFileBytes(bytes);
    if (!picture) return {};
    const auto size = picture->size();
    return {size.width, size.height};
}
#endif

class ArtworkCacheTest : public testing::Test {
protected:
    Path dir = testutil::tempDir() / "artwork-cache";
    void SetUp() override {
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir / "music" / "CD1");
    }
};
} // namespace
TEST_F(ArtworkCacheTest, GeneratesTheThumbnailPreservingAspectAndReusesTheCache) {
    ArtworkCache cache(dir / "thumbs");
    const auto image = bitmap();
    const auto smallRef = cache.thumbnail(image);
    ASSERT_TRUE(smallRef);
    EXPECT_EQ(dimensions(smallRef->path), (std::pair<unsigned, unsigned>{256, 128}));
    const auto reused = cache.thumbnail(image);
    ASSERT_TRUE(reused);
    EXPECT_EQ(smallRef->key, reused->key);
    EXPECT_EQ(smallRef->path, reused->path);
    EXPECT_EQ(smallRef->path.extension(), L".jpg");
}
// Thumbnails are made at once on several threads, two of them asked for the same picture by each.
TEST_F(ArtworkCacheTest, SeveralThreadsMakeThumbnailsAtOnce) {
    ArtworkCache cache(dir / "thumbs");
    std::vector<std::future<std::optional<ArtworkReference>>> made;
    made.reserve(8);
    for (int i = 0; i < 8; ++i)
        made.push_back(
            std::async(std::launch::async, [&cache, i] { return cache.thumbnail(bitmap(800, 400, uint8_t(40 + i / 2 * 30))); }));
    std::set<std::string> keys;
    for (auto& thumbnail : made) {
        const auto ref = thumbnail.get();
        ASSERT_TRUE(ref);
        EXPECT_EQ(dimensions(ref->path), (std::pair<unsigned, unsigned>{256, 128}));
        keys.insert(ref->key);
    }
    EXPECT_EQ(keys.size(), 4u);
    size_t files = 0;
    for (const auto& entry : std::filesystem::directory_iterator(dir / "thumbs")) files += entry.path().extension() == L".jpg";
    EXPECT_EQ(files, 4u);
}
TEST_F(ArtworkCacheTest, RejectsCorruptOversizedDimensionsAndCancellationWithoutPublishing) {
    ArtworkCache cache(dir / "thumbs");
    ArtworkCandidate corrupt;
    corrupt.bytes = {1, 2, 3};
    EXPECT_FALSE(cache.thumbnail(corrupt));
    auto huge = bitmap(4, 4);
    huge.bytes[18] = 0xff;
    huge.bytes[19] = 0xff;
    EXPECT_FALSE(cache.thumbnail(huge));
    ArtworkCandidate oversized;
    oversized.bytes.resize(size_t(kMaxArtworkBytes) + 1);
    EXPECT_FALSE(cache.thumbnail(oversized));
    auto image = bitmap();
    CancellationToken token;
    token.cancel();
    EXPECT_FALSE(cache.thumbnail(image, token));
    for (const auto& entry : std::filesystem::directory_iterator(dir / "thumbs")) ADD_FAILURE() << entry.path();
}
TEST_F(ArtworkCacheTest, FileVersionChangesAndEmbeddedDigestsInvalidateTheKey) {
    ArtworkCache cache(dir / "thumbs");
    const auto file = dir / "cover.png";
    save(file, bitmap());
    ArtworkCandidate external;
    external.file = file;
    const auto first = cache.thumbnail(external);
    ASSERT_TRUE(first);
    save(file, bitmap(100, 100, 200));
    const auto changed = cache.thumbnail(external);
    ASSERT_TRUE(changed);
    EXPECT_NE(first->key, changed->key);
    const auto embedded1 = cache.thumbnail(bitmap(100, 100, 70));
    const auto embedded2 = cache.thumbnail(bitmap(100, 100, 80));
    ASSERT_TRUE(embedded1);
    ASSERT_TRUE(embedded2);
    EXPECT_NE(embedded1->key, embedded2->key);
}
TEST_F(ArtworkCacheTest, DiskCacheEvictsOldThumbnailsToItsByteLimit) {
    ArtworkCache probe(dir / "probe");
    const auto first = probe.thumbnail(bitmap());
    ASSERT_TRUE(first);
    const auto limit = std::filesystem::file_size(first->path) + 10;
    ArtworkCache cache(dir / "thumbs", limit);
    ASSERT_TRUE(cache.thumbnail(bitmap()));
    ASSERT_TRUE(cache.thumbnail(bitmap(800, 400, 100)));
    uintmax_t total = 0;
    for (const auto& entry : std::filesystem::directory_iterator(dir / "thumbs")) total += entry.file_size();
    EXPECT_LE(total, limit);
}
TEST_F(ArtworkCacheTest, AFullDiskCacheMakesRoomForMoreThanOneThumbnail) {
    const auto thumbs = dir / "thumbs";
    std::filesystem::create_directories(thumbs);
    for (int i = 0; i < 100; ++i)
        std::ofstream(thumbs / ("old" + std::to_string(i) + ".jpg"), std::ios::binary) << std::string(1000, 'x');
    ArtworkCache cache(thumbs, 100'000);
    ASSERT_TRUE(cache.thumbnail(bitmap()));
    uintmax_t total = 0;
    for (const auto& entry : std::filesystem::directory_iterator(thumbs)) total += entry.file_size();
    EXPECT_LE(total, 90'000U);
}
TEST_F(ArtworkCacheTest, WebpWorksWithoutTheWindowsCodec) {
    ArtworkCache cache(dir / "thumbs");
    std::vector<uint8_t> rgba(size_t{32} * 16 * 4, 120);
    uint8_t* output = nullptr;
    const auto size = WebPEncodeLosslessRGBA(rgba.data(), 32, 16, 32 * 4, &output);
    ASSERT_GT(size, 0u);
    ArtworkCandidate image;
    image.bytes.assign(output, output + size);
    WebPFree(output);
    const auto ref = cache.thumbnail(image);
    ASSERT_TRUE(ref);
    EXPECT_EQ(dimensions(ref->path), (std::pair<unsigned, unsigned>{32, 16}));
}
// A FLAC whose only picture is of type Other, without a MIME type or size, as a user's files hold, shows it as its cover;
// a front cover, where the file has one, still comes first.
TEST_F(ArtworkCacheTest, AnEmbeddedPictureOfTypeOtherIsTheCoverWithoutAFrontCover) {
    ArtworkCache cache(dir / "thumbs");
    const auto file = dir / "music" / "other.flac";
    std::filesystem::copy_file(testutil::testFile("16-44.1k"), file);
    const auto other = bitmap(60, 30, 90), front = bitmap(30, 60, 50);
    {
        TagLib::FLAC::File tags(file.c_str());
        auto* picture = new TagLib::FLAC::Picture;
        picture->setType(TagLib::FLAC::Picture::Other);
        picture->setData(TagLib::ByteVector(reinterpret_cast<const char*>(other.bytes.data()), unsigned(other.bytes.size())));
        tags.addPicture(picture);
        ASSERT_TRUE(tags.save());
    }
    const ArtworkRequest request{ArtworkKind::Track, 0, camel::utf8Of(file)};
    const auto shown = cache.get(nullptr, request);
    ASSERT_TRUE(shown);
    EXPECT_EQ(dimensions(shown->path), (std::pair<unsigned, unsigned>{60, 30}));
    {
        TagLib::FLAC::File tags(file.c_str());
        auto* picture = new TagLib::FLAC::Picture;
        picture->setType(TagLib::FLAC::Picture::FrontCover);
        picture->setData(TagLib::ByteVector(reinterpret_cast<const char*>(front.bytes.data()), unsigned(front.bytes.size())));
        tags.addPicture(picture);
        ASSERT_TRUE(tags.save());
    }
    const auto preferred = cache.get(nullptr, request);
    ASSERT_TRUE(preferred);
    EXPECT_EQ(dimensions(preferred->path), (std::pair<unsigned, unsigned>{30, 60}));
}

// The formats whose tags mark a picture's type, as ID3 does in an MP3, a WAV, an AIFF and a DSF, show a picture of type
// Other as their cover too, as a FLAC does.
TEST_F(ArtworkCacheTest, APictureOfTypeOtherIsTheCoverInEveryTaggedFormat) {
    ArtworkCache cache(dir / "thumbs");
    const auto music = dir / "music";
    const std::vector<int32_t> silence(size_t{2} * 4410, 0);
    testutil::writeMp3(music / "other.mp3", std::vector<int32_t>(size_t{2} * 44100, 0), 44100, 16, 2, true);
    camel::audio::testaudio::writeWav(music / "other.wav", silence, 44100, 16, 2);
    camel::audio::testaudio::writeAiff(music / "other.aiff", silence, 44100, 16, 2);
    dsdfixture::writeFile(music / "other.dsf", dsdfixture::dsf(dsdfixture::rawDsd(size_t{4096} * 4, 2), {.id3 = false}));
    const auto image = bitmap(48, 24, 120);
    const TagLib::List<TagLib::VariantMap> other{TagLib::VariantMap{
        {"data", TagLib::ByteVector(reinterpret_cast<const char*>(image.bytes.data()), unsigned(image.bytes.size()))},
        {"mimeType", TagLib::String("image/bmp")},
        {"pictureType", TagLib::String("Other")}}};
    {
        TagLib::MPEG::File tags((music / "other.mp3").c_str());
        ASSERT_TRUE(tags.setComplexProperties("PICTURE", other));
        ASSERT_TRUE(tags.save());
    }
    {
        TagLib::RIFF::WAV::File tags((music / "other.wav").c_str());
        ASSERT_TRUE(tags.setComplexProperties("PICTURE", other));
        ASSERT_TRUE(tags.save());
    }
    {
        TagLib::RIFF::AIFF::File tags((music / "other.aiff").c_str());
        ASSERT_TRUE(tags.setComplexProperties("PICTURE", other));
        ASSERT_TRUE(tags.save());
    }
    {
        TagLib::DSF::File tags((music / "other.dsf").c_str());
        ASSERT_TRUE(tags.setComplexProperties("PICTURE", other));
        ASSERT_TRUE(tags.save());
    }
    for (const char* name : {"other.mp3", "other.wav", "other.aiff", "other.dsf"}) {
        const auto cover = cache.get(nullptr, {ArtworkKind::Track, 0, camel::utf8Of(music / name)});
        EXPECT_TRUE(cover) << name;
        if (cover) EXPECT_EQ(dimensions(cover->path), (std::pair<unsigned, unsigned>{48, 24})) << name;
    }
}

TEST_F(ArtworkCacheTest, TheFrontCoverOfAnApeTagIsTheCover) {
    ArtworkCache cache(dir / "thumbs");
    const auto file = dir / "music" / "track.ape";
    testutil::copyFixture("ape-short.ape", file);
    const auto image = bitmap(48, 24, 120);
    {
        TagLib::APE::File tags(file.c_str());
        TagLib::ByteVector cover("cover.bmp");
        cover.append('\0');
        cover.append(TagLib::ByteVector(reinterpret_cast<const char*>(image.bytes.data()), unsigned(image.bytes.size())));
        tags.APETag(true)->setData("Cover Art (Front)", cover);
        ASSERT_TRUE(tags.save());
    }
    const auto cover = cache.get(nullptr, {ArtworkKind::Track, 0, camel::utf8Of(file)});
    ASSERT_TRUE(cover);
    EXPECT_EQ(dimensions(cover->path), (std::pair<unsigned, unsigned>{48, 24}));
}

// A file whose only picture is of another kind, as a back cover, shows that rather than none; a file icon, 32 pixels
// square by its definition, is no cover.
TEST_F(ArtworkCacheTest, AnyEmbeddedPictureButAFileIconIsTheCoverWhenNothingBetterIsThere) {
    ArtworkCache cache(dir / "thumbs");
    const auto back = dir / "music" / "back.flac", icon = dir / "music" / "CD1" / "icon.flac";
    const auto image = bitmap(50, 25, 80);
    for (const auto& [file, type] :
         {std::pair{back, TagLib::FLAC::Picture::BackCover}, std::pair{icon, TagLib::FLAC::Picture::FileIcon}}) {
        std::filesystem::copy_file(testutil::testFile("16-44.1k"), file);
        TagLib::FLAC::File tags(file.c_str());
        auto* picture = new TagLib::FLAC::Picture;
        picture->setType(type);
        picture->setData(TagLib::ByteVector(reinterpret_cast<const char*>(image.bytes.data()), unsigned(image.bytes.size())));
        tags.addPicture(picture);
        ASSERT_TRUE(tags.save());
    }
    const auto shown = cache.get(nullptr, {ArtworkKind::Track, 0, camel::utf8Of(back)});
    ASSERT_TRUE(shown);
    EXPECT_EQ(dimensions(shown->path), (std::pair<unsigned, unsigned>{50, 25}));
    EXPECT_FALSE(cache.get(nullptr, {ArtworkKind::Track, 0, camel::utf8Of(icon)}));
}

// An album whose first track holds no picture takes the cover of a later one that does.
TEST_F(ArtworkCacheTest, AnAlbumTakesTheCoverOfItsFirstTrackThatHasOne) {
    const auto album = dir / "music" / "Album";
    std::filesystem::create_directories(album);
    const auto image = bitmap(70, 35, 60);
    for (const int number : {1, 2}) {
        const auto file = album / ("0" + std::to_string(number) + ".flac");
        std::filesystem::copy_file(testutil::testFile("16-44.1k"), file);
        TagLib::FLAC::File tags(file.c_str());
        TagLib::PropertyMap values;
        values.insert("ALBUM", TagLib::StringList("Album"));
        values.insert("TRACKNUMBER", TagLib::StringList(TagLib::String::number(number)));
        tags.setProperties(values);
        if (number == 2) {
            auto* picture = new TagLib::FLAC::Picture;
            picture->setType(TagLib::FLAC::Picture::FrontCover);
            picture->setData(TagLib::ByteVector(reinterpret_cast<const char*>(image.bytes.data()), unsigned(image.bytes.size())));
            tags.addPicture(picture);
        }
        ASSERT_TRUE(tags.save());
    }
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    const auto id = store.openReader().scalar("SELECT id FROM albums WHERE title='Album'");
    ASSERT_TRUE(id);
    ArtworkCache cache(dir / "thumbs");
    const auto cover = cache.get(&store, {ArtworkKind::Album, *id});
    ASSERT_TRUE(cover);
    EXPECT_EQ(dimensions(cover->path), (std::pair<unsigned, unsigned>{70, 35}));
}

// A FLAC whose picture is kept in its Vorbis comments, as METADATA_BLOCK_PICTURE, rather than in a PICTURE block, shows it
// for its track and its album.
TEST_F(ArtworkCacheTest, APictureInTheVorbisCommentsIsTheCover) {
    const auto album = dir / "music" / "Comment album";
    std::filesystem::create_directories(album);
    const auto file = album / "song.flac";
    std::filesystem::copy_file(testutil::testFile("16-44.1k"), file);
    const auto image = bitmap(64, 32, 110);
    {
        TagLib::FLAC::File tags(file.c_str());
        TagLib::PropertyMap values;
        values.insert("ALBUM", TagLib::StringList("Comment album"));
        tags.setProperties(values);
        auto* picture = new TagLib::FLAC::Picture;
        picture->setType(TagLib::FLAC::Picture::FrontCover);
        picture->setMimeType("image/bmp");
        picture->setData(TagLib::ByteVector(reinterpret_cast<const char*>(image.bytes.data()), unsigned(image.bytes.size())));
        tags.xiphComment(true)->addPicture(picture);
        ASSERT_TRUE(tags.save());
    }
    {
        TagLib::FLAC::File tags(file.c_str());
        ASSERT_TRUE(tags.pictureList().isEmpty()) << "the picture is in the comments alone";
    }
    ArtworkCache cache(dir / "thumbs");
    const auto track = cache.get(nullptr, {ArtworkKind::Track, 0, camel::utf8Of(file)});
    ASSERT_TRUE(track);
    EXPECT_EQ(dimensions(track->path), (std::pair<unsigned, unsigned>{64, 32}));
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    const auto id = store.openReader().scalar("SELECT id FROM albums WHERE title='Comment album'");
    ASSERT_TRUE(id);
    const auto cover = cache.get(&store, {ArtworkKind::Album, *id});
    ASSERT_TRUE(cover);
    EXPECT_EQ(dimensions(cover->path), (std::pair<unsigned, unsigned>{64, 32}));
}

TEST_F(ArtworkCacheTest, PlaybackPrefersEmbeddedThenFolderThenDiscParent) {
    ArtworkCache cache(dir / "thumbs");
    const auto file = dir / "music" / "CD1" / "song.flac";
    std::filesystem::copy_file(testutil::testFile("16-44.1k"), file);
    const auto front = bitmap(80, 40, 70), folder = bitmap(40, 80, 100);
    {
        TagLib::FLAC::File tags(file.c_str());
        auto* back = new TagLib::FLAC::Picture;
        back->setType(TagLib::FLAC::Picture::BackCover);
        back->setData(TagLib::ByteVector(reinterpret_cast<const char*>(folder.bytes.data()), unsigned(folder.bytes.size())));
        tags.addPicture(back);
        auto* picture = new TagLib::FLAC::Picture;
        picture->setType(TagLib::FLAC::Picture::FrontCover);
        picture->setMimeType("image/bmp");
        picture->setData(TagLib::ByteVector(reinterpret_cast<const char*>(front.bytes.data()), unsigned(front.bytes.size())));
        tags.addPicture(picture);
        ASSERT_TRUE(tags.save());
    }
    save(file.parent_path() / "cover.jpg", folder);
    const ArtworkRequest request{ArtworkKind::Track, 0, camel::utf8Of(file)};
    const auto renamed = dir / "music" / "wrong-extension.wav";
    std::filesystem::copy_file(file, renamed);
    const auto renamedCover = cache.get(nullptr, {ArtworkKind::Track, 0, camel::utf8Of(renamed)});
    ASSERT_TRUE(renamedCover);
    EXPECT_EQ(dimensions(renamedCover->path), (std::pair<unsigned, unsigned>{80, 40}));
    const auto preferred = cache.get(nullptr, request);
    ASSERT_TRUE(preferred);
    EXPECT_EQ(dimensions(preferred->path), (std::pair<unsigned, unsigned>{80, 40}));
    {
        TagLib::FLAC::File tags(file.c_str());
        tags.removePictures();
        ASSERT_TRUE(tags.save());
    }
    const auto fallback = cache.get(nullptr, request);
    ASSERT_TRUE(fallback);
    EXPECT_EQ(dimensions(fallback->path), (std::pair<unsigned, unsigned>{40, 80}));
    std::filesystem::rename(file.parent_path() / "cover.jpg", dir / "music" / "cover.jpg");
    const auto parent = cache.get(nullptr, request);
    ASSERT_TRUE(parent);
    EXPECT_EQ(dimensions(parent->path), (std::pair<unsigned, unsigned>{40, 80}));
}
TEST_F(ArtworkCacheTest, AlbumAndFolderUseOwnImagesThenTheFirstAlbumAndHideOfflineRoots) {
    const auto music = dir / "music";
    const auto disc = music / "CD1";
    save(disc / "cover.jpg", bitmap(80, 40));
    const auto song = disc / "song.flac";
    std::filesystem::copy_file(testutil::testFile("16-44.1k"), song);
    LibraryStore store(dir / "db");
    store
        .write([&](camel::server::sqlite::Database& db) {
            db.exec("INSERT INTO roots(id,path,online,added) VALUES(1,'test',1,0)");
            db.prepare("INSERT INTO folders(id,root_id,path) VALUES(1,1,?)").bind(1, camel::utf8Of(music)).run();
            db.prepare("INSERT INTO folders(id,root_id,parent_id,path) VALUES(2,1,1,?)").bind(1, camel::utf8Of(disc)).run();
            db.exec("INSERT INTO albums(id,folder_id,grouping_key,title,added) VALUES(1,1,'album','Album',0)");
            db.prepare("INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime) VALUES(1,2,1,?,'audio',1,1)")
                .bind(1, camel::utf8Of(song))
                .run();
            db.exec("INSERT INTO tracks(id,file_id,album_id,title) VALUES(1,1,1,'Song')");
        })
        .get();
    ArtworkCache cache(dir / "thumbs");
    const auto album = cache.get(&store, {ArtworkKind::Album, 1});
    const auto root = cache.get(&store, {ArtworkKind::Folder, 1});
    ASSERT_TRUE(album);
    ASSERT_TRUE(root);
    EXPECT_EQ(album->key, root->key);
    save(music / "cover.png", bitmap(40, 80));
    const auto own = cache.get(&store, {ArtworkKind::Folder, 1});
    ASSERT_TRUE(own);
    EXPECT_EQ(dimensions(own->path), (std::pair<unsigned, unsigned>{40, 80}));
    store.write([](camel::server::sqlite::Database& db) { db.exec("UPDATE roots SET online=0"); }).get();
    EXPECT_FALSE(cache.get(&store, {ArtworkKind::Album, 1}));
    EXPECT_FALSE(cache.get(&store, {ArtworkKind::Folder, 1}));
}
TEST_F(ArtworkCacheTest, ScannedCoversAreServedWithoutReadingTheirSourceAgain) {
    const auto folder = dir / "music" / "Folder album", embedded = dir / "music" / "Embedded album";
    std::filesystem::create_directories(folder);
    std::filesystem::create_directories(embedded);
    save(folder / "cover.jpg", bitmap(80, 40));
    std::filesystem::copy_file(testutil::testFile("16-44.1k"), folder / "song.flac");
    const auto song = embedded / "song.flac";
    std::filesystem::copy_file(testutil::testFile("16-44.1k"), song);
    {
        TagLib::FLAC::File tags(song.c_str());
        TagLib::PropertyMap values;
        values.insert("ALBUM", TagLib::StringList("Embedded"));
        tags.setProperties(values);
        auto* picture = new TagLib::FLAC::Picture;
        picture->setType(TagLib::FLAC::Picture::FrontCover);
        picture->setMimeType("image/bmp");
        const auto bytes = bitmap(40, 80).bytes;
        picture->setData(TagLib::ByteVector(reinterpret_cast<const char*>(bytes.data()), unsigned(bytes.size())));
        tags.addPicture(picture);
        ASSERT_TRUE(tags.save());
    }
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    ASSERT_EQ(store.openReader().scalar("SELECT COUNT(*) FROM albums WHERE cover_id IS NOT NULL").value(), 2);

    std::vector<int64_t> albums;
    auto reader = store.openReader();
    for (auto rows = reader.prepare("SELECT id FROM albums ORDER BY id"); rows.step();) albums.push_back(rows.integer(0));
    ArtworkCache cache(dir / "thumbs");
    EXPECT_EQ(cache.prepare(store, {}), 2u);
    EXPECT_EQ(cache.prepare(store, {}), 0u);
    std::vector<ArtworkReference> covers;
    for (const auto album : albums) {
        auto cover = cache.get(&store, {ArtworkKind::Album, album});
        ASSERT_TRUE(cover);
        covers.push_back(*cover);
    }
    // With the sources unreadable, the thumbnails still come from the cache: nothing is read from them again.
    std::filesystem::rename(folder / "cover.jpg", dir / "moved.jpg");
    std::filesystem::rename(song, dir / "moved.flac");
    for (size_t i = 0; i < albums.size(); ++i) {
        const auto again = cache.get(&store, {ArtworkKind::Album, albums[i]});
        ASSERT_TRUE(again);
        EXPECT_EQ(again->key, covers[i].key);
    }
    EXPECT_EQ(cache.prepare(store, [] { return true; }), 0u);
}
TEST(ArtworkCachePrepare, ACoverThatCouldNotBeMadeIsNotReadAgainUntilItsFileChanges) {
    const Path dir = testutil::tempDir() / "artwork-cache-failed";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const auto folder = dir / "music" / "Album";
    std::filesystem::create_directories(folder);
    {
        std::ofstream broken(folder / "cover.jpg", std::ios::binary);
        broken << std::string(5000, 'x');
    }
    std::filesystem::copy_file(testutil::testFile("16-44.1k"), folder / "song.flac");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    ASSERT_EQ(store.openReader().scalar("SELECT COUNT(*) FROM albums WHERE cover_id IS NOT NULL").value(), 1);
    ArtworkCache cache(dir / "thumbs");
    EXPECT_EQ(cache.prepare(store, {}), 0u);
    // The file now reads as a picture, but the library still records the version that failed: the next pass, after
    // another change to the library, leaves it alone.
    const auto version = std::filesystem::last_write_time(folder / "cover.jpg");
    save(folder / "cover.jpg", bitmap(80, 40));
    std::filesystem::last_write_time(folder / "cover.jpg", version);
    store.write([](camel::server::sqlite::Database& db) { db.exec("UPDATE roots SET display='Music'"); }).get();
    EXPECT_EQ(cache.prepare(store, {}), 0u);
    // A scan records the new version, which is read.
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(cache.prepare(store, {}), 1u);
    EXPECT_EQ(cache.prepare(store, {}), 0u);
    cache.clear();
    EXPECT_EQ(cache.prepare(store, {}), 1u);
}
TEST(ArtworkCachePrepare, ACoverWhoseStorageWasAwayIsMadeOnceItIsBack) {
    const Path dir = testutil::tempDir() / "artwork-cache-away";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const auto folder = dir / "music" / "Album";
    std::filesystem::create_directories(folder);
    save(folder / "cover.jpg", bitmap(80, 40));
    std::filesystem::copy_file(testutil::testFile("16-44.1k"), folder / "song.flac");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    ArtworkCache cache(dir / "thumbs");
    std::filesystem::rename(dir / "music", dir / "away");
    EXPECT_EQ(cache.prepare(store, {}), 0u);
    std::filesystem::rename(dir / "away", dir / "music");
    store.write([](camel::server::sqlite::Database& db) { db.exec("UPDATE roots SET display='Music'"); }).get();
    EXPECT_EQ(cache.prepare(store, {}), 1u);
}
// With more covers than the cache holds, warming fills it and stops: making more would only delete thumbnails, each to be
// read from the storage again by the next pass.
TEST(ArtworkCachePrepare, WarmingStopsWhenTheCacheIsFull) {
    const Path dir = testutil::tempDir() / "artwork-cache-full";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    constexpr size_t kAlbums = 12;
    for (size_t i = 0; i < kAlbums; ++i) {
        const auto name = "Album " + std::to_string(10 + i);
        const auto folder = dir / "music" / name;
        std::filesystem::create_directories(folder);
        save(folder / "cover.jpg", bitmap(80, 40));
        std::filesystem::copy_file(testutil::testFile("16-44.1k"), folder / "song.flac");
        TagLib::FLAC::File tags((folder / "song.flac").c_str());
        TagLib::PropertyMap values;
        values.insert("ALBUM", TagLib::StringList(name));
        tags.setProperties(values);
        ASSERT_TRUE(tags.save());
    }
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    std::vector<int64_t> albums;
    auto reader = store.openReader();
    for (auto rows = reader.prepare("SELECT id FROM albums WHERE cover_id IS NOT NULL ORDER BY sort_key,id"); rows.step();)
        albums.push_back(rows.integer(0));
    ASSERT_EQ(albums.size(), kAlbums);
    ArtworkCache probe(dir / "probe");
    const auto one = probe.thumbnail(bitmap(80, 40));
    ASSERT_TRUE(one);
    const auto size = std::filesystem::file_size(one->path);
    const auto thumbnails = [&] { return size_t(std::ranges::distance(std::filesystem::directory_iterator(dir / "thumbs"))); };

    ArtworkCache cache(dir / "thumbs", size * 5 + size / 2);
    const size_t made = cache.prepare(store, {});
    EXPECT_LT(made, kAlbums);
    EXPECT_EQ(thumbnails(), made); // none of those it made was deleted
    // A cover shown past them is made then, and the next pass reads none from the storage.
    ASSERT_TRUE(cache.get(&store, {ArtworkKind::Album, albums.back()}));
    EXPECT_EQ(cache.prepare(store, {}), 0u);
}
// The albums a scan writes have their thumbnails made during it, so the wall finds them made once it ends.
TEST(ArtworkCacheWarmer, AScanLeavesItsAlbumsThumbnailsMade) {
    using namespace std::chrono_literals;
    const Path dir = testutil::tempDir() / "artwork-scan-thumbnails";
    std::error_code removed;
    std::filesystem::remove_all(dir, removed);
    for (const char* name : {"One", "Two", "Three"}) {
        const auto folder = dir / "music" / name;
        std::filesystem::create_directories(folder);
        save(folder / "cover.jpg", bitmap(80, 40, uint8_t(name[1])));
        std::filesystem::copy_file(testutil::testFile("16-44.1k"), folder / "song.flac");
        TagLib::FLAC::File tags((folder / "song.flac").c_str());
        TagLib::PropertyMap values;
        values.insert("ALBUM", TagLib::StringList(name));
        tags.setProperties(values);
        ASSERT_TRUE(tags.save());
    }
    std::filesystem::create_directories(dir / "data");
    LocalServer server(camel::Settings{}, dir / "data" / "settings.json");
    Command add;
    add.kind = CommandKind::AddLibraryRoot;
    add.path = camel::utf8Of(dir / "music");
    server.submit(add);
    const auto waitFor = [](const std::function<bool()>& done, std::chrono::milliseconds limit) {
        const auto end = std::chrono::steady_clock::now() + limit;
        while (!done() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(20ms);
        return done();
    };
    ASSERT_TRUE(
        waitFor([&] { return server.browseAlbums(AlbumSort::Title, std::nullopt, 0, 10, std::nullopt).total == 3; }, 20s));
    ASSERT_TRUE(waitFor([&] { return server.libraryScanProgress().scans == 0; }, 20s));
    const auto thumbnails = [&] {
        size_t count = 0;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(dir / "data" / "thumbs", ec))
            count += entry.path().extension() == L".jpg";
        return count;
    };
    EXPECT_TRUE(waitFor([&] { return thumbnails() == 3; }, 3s)) << thumbnails() << " thumbnails";
    server.shutdown();
}
// A cover asked for while the warmer makes thumbnails is not held behind them: the warmer stops at its next read.
TEST(ArtworkCacheWarmer, TheWarmerStopsForACoverBeingAskedFor) {
    using namespace std::chrono_literals;
    const Path dir = testutil::tempDir() / "artwork-warmer-yields";
    std::error_code removed;
    std::filesystem::remove_all(dir, removed);
    constexpr int kAlbums = 24;
    for (int i = 0; i < kAlbums; ++i) {
        const auto folder = dir / "music" / ("Album " + std::to_string(i));
        std::filesystem::create_directories(folder);
        save(folder / "cover.jpg", bitmap(800, 400, uint8_t(10 * i)));
        std::filesystem::copy_file(testutil::testFile("16-44.1k"), folder / "song.flac");
        TagLib::FLAC::File tags((folder / "song.flac").c_str());
        TagLib::PropertyMap values;
        values.insert("ALBUM", TagLib::StringList(("Album " + std::to_string(i)).c_str()));
        tags.setProperties(values);
        ASSERT_TRUE(tags.save());
    }
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    const auto last = store.openReader().scalar("SELECT MAX(id) FROM albums").value();
    ArtworkCache cache(dir / "thumbs");
    std::atomic<bool> asked = false;
    auto warming = std::async(std::launch::async, [&] { return cache.prepare(store, [&] { return asked.load(); }, {}, 1); });
    const auto end = std::chrono::steady_clock::now() + 20s;
    std::error_code ec;
    while (std::filesystem::is_empty(dir / "thumbs", ec) && std::chrono::steady_clock::now() < end)
        std::this_thread::sleep_for(5ms);
    asked = true;
    ASSERT_EQ(warming.wait_for(2s), std::future_status::ready);
    EXPECT_LT(warming.get(), size_t(kAlbums));
    EXPECT_TRUE(cache.get(&store, {ArtworkKind::Album, last}));
}

#if defined(_WIN32)
// A track's cover read from a storage that holds the read up holds up no other cover.
TEST(ArtworkCacheHang, ACoverReadThatHangsHoldsUpNoOtherCover) {
    using namespace std::chrono_literals;
    const Path dir = testutil::tempDir() / "artwork-cache-hang";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    ArtworkCache cache(dir / "thumbs");
    const auto slow = dir / "slow.flac", other = dir / "other.flac";
    for (const auto& file : {slow, other}) {
        std::filesystem::copy_file(testutil::testFile("16-44.1k"), file);
        embedPicture(file, bitmap(80, 40, 70));
    }
    HeldOpen held(slow);
    ASSERT_TRUE(held.granted());
    auto hanging =
        std::async(std::launch::async, [&] { return cache.get(nullptr, {ArtworkKind::Track, 0, camel::utf8Of(slow)}); });
    for (int i = 0; i < 500 && !held.asked(); ++i) std::this_thread::sleep_for(10ms);
    ASSERT_TRUE(held.asked());
    auto second =
        std::async(std::launch::async, [&] { return cache.get(nullptr, {ArtworkKind::Track, 0, camel::utf8Of(other)}); });
    const bool soon = second.wait_for(1s) == std::future_status::ready;
    held.release();
    EXPECT_TRUE(soon);
    EXPECT_TRUE(second.get());
    EXPECT_TRUE(hanging.get());
}
#endif
