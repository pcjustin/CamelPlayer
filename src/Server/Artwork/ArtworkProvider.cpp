// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Artwork/ArtworkProvider.h"

#include <climits>
#include <cwctype>
#include <exception>
#include <stdexcept>
#include <fstream>
#include <iterator>
#include <optional>
#include <utility>
#include <taglib/flacfile.h>
#include <taglib/flacpicture.h>
#include <taglib/xiphcomment.h>
#include <taglib/wavfile.h>
#include <taglib/aifffile.h>
#include <taglib/apefile.h>
#include <taglib/mp4file.h>
#include <taglib/mpegfile.h>
#include <taglib/dsffile.h>
#include <taglib/dsdifffile.h>
#include "Engine/decode/FormatProbe.h"
#include <taglib/tfilestream.h>
#include <taglib/tvariant.h>

#include "Common/platform/Paths.h"
#include "Common/platform/TextEncoding.h"
#include "Common/util/Log.h"

namespace camel::server {
namespace {

constexpr std::u16string_view kNames[] = {u"cover", u"folder", u"front"};
constexpr std::pair<std::u16string_view, const char*> kExtensions[] = {
    {u".jpg", "image/jpeg"}, {u".jpeg", "image/jpeg"}, {u".png", "image/png"}, {u".webp", "image/webp"}};

std::u16string lower(std::u16string s) {
    for (auto& c : s) c = char16_t(std::towlower(c));
    return s;
}

// The best-ranked cover image directly in `folder`.
std::optional<ArtworkCandidate> folderImageFile(const std::filesystem::path& folder, const std::string& source,
                                                const CancellationToken& token) {
    std::error_code ec;
    if (folder.empty() || !std::filesystem::is_directory(folder, ec)) return std::nullopt;
    std::optional<std::pair<size_t, std::filesystem::path>> best; // rank, path
    for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
        if (token.cancelled()) return std::nullopt;
        if (!entry.is_regular_file(ec)) continue;
        if (const auto rank = folderArtworkRank(entry.path()); rank && (!best || rank->first < best->first))
            best = {rank->first, entry.path()};
    }
    if (!best) return std::nullopt;
    const auto size = std::filesystem::file_size(best->second, ec);
    if (ec || size == 0 || size > kMaxArtworkBytes) return std::nullopt;
    ArtworkCandidate candidate;
    candidate.mime = kExtensions[best->first % std::size(kExtensions)].second;
    candidate.source = source;
    candidate.file = best->second;
    return candidate;
}

class ImageStream : public TagLib::FileStream {
public:
    ImageStream(const std::filesystem::path& path, CancellationToken token)
        : FileStream(path.c_str(), true), token_(std::move(token)) {}
    TagLib::ByteVector readBlock(size_t length) override {
        if (token_.cancelled() || length > budget_) throw std::runtime_error("artwork metadata read limit");
        budget_ -= length;
        return FileStream::readBlock(length);
    }

private:
    size_t budget_ = 64ull << 20;
    CancellationToken token_;
};
// The cover (see rankOf), or with `artist` the picture of the lead artist or the artist (ID3 APIC and FLAC PICTURE types
// 7 and 8), the lead artist first.
class EmbeddedProvider final : public IArtworkProvider {
public:
    explicit EmbeddedProvider(bool artist) : artist_(artist) {}
    std::string id() const override { return artist_ ? "embedded-artist" : "embedded"; }
    bool needsNetwork() const override { return false; }
    std::vector<ArtworkCandidate> find(const ArtworkQuery& query, const CancellationToken& token) override {
        const auto& path = query.firstTrack;
        if (path.empty() || token.cancelled()) return {};
        ImageStream stream(path, token);
        std::unique_ptr<TagLib::File> file;
        switch (audio::probeFormat(path)) {
        case audio::AudioFormat::Flac:
            file = std::make_unique<TagLib::FLAC::File>(&stream, false);
            break;
        case audio::AudioFormat::Wav:
        case audio::AudioFormat::Dts:
        case audio::AudioFormat::Adpcm:
            file = std::make_unique<TagLib::RIFF::WAV::File>(&stream, false);
            break;
        case audio::AudioFormat::Aiff:
            file = std::make_unique<TagLib::RIFF::AIFF::File>(&stream, false);
            break;
        case audio::AudioFormat::Alac:
        case audio::AudioFormat::Aac:
            file = std::make_unique<TagLib::MP4::File>(&stream, false);
            break;
        case audio::AudioFormat::Mp3:
            file = std::make_unique<TagLib::MPEG::File>(&stream, false);
            break;
        case audio::AudioFormat::Ape:
            file = std::make_unique<TagLib::APE::File>(&stream, false);
            break;
        case audio::AudioFormat::Dsd: {
            const auto header = stream.readBlock(4);
            stream.seek(0);
            if (header == TagLib::ByteVector("DSD ", 4))
                file = std::make_unique<TagLib::DSF::File>(&stream, false);
            else
                file = std::make_unique<TagLib::DSDIFF::File>(&stream, false);
            break;
        }
        }
        if (!file || !file->isValid()) return {};
        std::optional<ArtworkCandidate> best;
        int bestRank = INT_MAX;
        const auto consider = [&](const TagLib::String& type, const TagLib::ByteVector& bytes) {
            const auto rank = rankOf(type);
            if (!rank || *rank >= bestRank || bytes.isEmpty() || bytes.size() > kMaxArtworkBytes) return;
            best.emplace();
            best->source = id();
            best->bytes.assign(bytes.begin(), bytes.end());
            bestRank = *rank;
        };
        for (const auto& picture : file->complexProperties("PICTURE"))
            consider(picture.value("pictureType").toString(), picture.value("data").toByteVector());
        // Some taggers keep a FLAC's pictures in its Vorbis comments: METADATA_BLOCK_PICTURE, or the older COVERART,
        // which has no type.
        if (auto* flac = dynamic_cast<TagLib::FLAC::File*>(file.get()); flac && flac->hasXiphComment()) {
            auto* comments = flac->xiphComment();
            for (const auto* picture : comments->pictureList())
                consider(TagLib::FLAC::Picture::typeToString(picture->type()), picture->data());
            const auto& fields = comments->fieldListMap();
            if (const auto coverArt = fields.find("COVERART"); coverArt != fields.end())
                for (const auto& encoded : coverArt->second)
                    consider({}, TagLib::ByteVector::fromBase64(encoded.data(TagLib::String::Latin1)));
        }
        if (!best) return {};
        return {std::move(*best)};
    }

private:
    // Lower wins; nothing for a picture of another kind. An album's cover is its front cover or a picture of no type, then
    // one of type Other, as some taggers mark every cover, then any other kind but a file icon, 32 pixels square.
    std::optional<int> rankOf(const TagLib::String& type) const {
        if (artist_) return type == "Lead Artist" ? std::optional(0) : type == "Artist" ? std::optional(1) : std::nullopt;
        if (type.isEmpty()) return 0;
        using Picture = TagLib::FLAC::Picture; // the picture types of ID3 and FLAC are one list
        switch (Picture::typeFromString(type)) {
        case Picture::FrontCover:
            return 0;
        case Picture::Other:
            return 1;
        case Picture::FileIcon:
        case Picture::OtherFileIcon:
            return std::nullopt;
        default:
            return 2;
        }
    }

    bool artist_;
};

class FolderProvider final : public IArtworkProvider {
public:
    explicit FolderProvider(bool parent) : parent_(parent) {}
    std::string id() const override { return parent_ ? "parent-folder" : "folder"; }
    bool needsNetwork() const override { return false; }
    std::vector<ArtworkCandidate> find(const ArtworkQuery& query, const CancellationToken& token) override {
        auto folder = query.albumFolder;
        if (parent_) {
            if (!isDiscFolderName(utf8Of(folder.filename()))) return {};
            folder = folder.parent_path();
        }
        if (auto image = folderImageFile(folder, id(), token)) {
            std::error_code ec;
            const auto size = std::filesystem::file_size(image->file, ec);
            if (ec || !size || size > kMaxArtworkBytes) return {};
            std::ifstream input(image->file, std::ios::binary);
            image->bytes.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
            if (image->bytes.size() != size) return {};
            return {std::move(*image)};
        }
        return {};
    }

private:
    bool parent_;
};

bool isAsciiLetter(char16_t c) {
    return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z');
}

// Optional spaces, optional zeros, then at least one digit.
bool numberFollows(std::u16string_view s) {
    size_t i = 0;
    while (i < s.size() && (s[i] == u' ' || s[i] == u'\t')) i++;
    return i < s.size() && s[i] >= u'0' && s[i] <= u'9';
}

} // namespace

void ArtworkChain::add(std::unique_ptr<IArtworkProvider> provider) {
    providers_.push_back(std::move(provider));
}

std::optional<ArtworkCandidate> ArtworkChain::first(const ArtworkQuery& query, const CancellationToken& token,
                                                    bool allowNetwork) const {
    for (const auto& provider : providers_) {
        if (token.cancelled()) return std::nullopt;
        if (provider->needsNetwork() && !allowNetwork) continue;
        try {
            auto candidates = provider->find(query, token);
            if (!candidates.empty()) return std::move(candidates.front());
        } catch (const std::exception& e) {
            log::warn("artwork: provider %s failed: %s", provider->id().c_str(), e.what());
        }
    }
    return std::nullopt;
}

std::vector<std::string> ArtworkChain::ids() const {
    std::vector<std::string> out;
    out.reserve(providers_.size());
    for (const auto& provider : providers_) out.push_back(provider->id());
    return out;
}

std::unique_ptr<IArtworkProvider> makeFolderArtworkProvider() {
    return std::make_unique<FolderProvider>(false);
}

std::optional<std::pair<size_t, const char*>> folderArtworkRank(const std::filesystem::path& file) {
    const std::u16string stem = lower(file.stem().u16string());
    const std::u16string ext = lower(file.extension().u16string());
    for (size_t n = 0; n < std::size(kNames); n++)
        for (size_t e = 0; e < std::size(kExtensions); e++)
            if (stem == kNames[n] && ext == kExtensions[e].first)
                return std::pair{n * std::size(kExtensions) + e, kExtensions[e].second};
    return std::nullopt;
}

std::optional<ArtworkCandidate> findFolderArtworkFile(const std::filesystem::path& folder, const CancellationToken& token) {
    return folderImageFile(folder, "folder", token);
}

std::unique_ptr<IArtworkProvider> makeParentFolderArtworkProvider() {
    return std::make_unique<FolderProvider>(true);
}

std::unique_ptr<IArtworkProvider> makeEmbeddedArtworkProvider() {
    return std::make_unique<EmbeddedProvider>(false);
}

std::unique_ptr<IArtworkProvider> makeEmbeddedArtistPictureProvider() {
    return std::make_unique<EmbeddedProvider>(true);
}

ArtworkChain localArtworkChain() {
    ArtworkChain chain;
    chain.add(makeFolderArtworkProvider());
    chain.add(makeEmbeddedArtworkProvider());
    chain.add(makeParentFolderArtworkProvider());
    return chain;
}

bool isDiscFolderName(std::string_view name) {
    const std::u16string folded = lower(platform::utf16FromUtf8(name));
    for (size_t i = 0; i < folded.size(); i++) {
        if (folded[i] == u'碟' && numberFollows(std::u16string_view(folded).substr(i + 1))) return true;
        if (i > 0 && isAsciiLetter(folded[i - 1])) continue;
        for (std::u16string_view word : {u"cd", u"disc", u"disk"})
            if (std::u16string_view(folded).substr(i, word.size()) == word &&
                numberFollows(std::u16string_view(folded).substr(i + word.size())))
                return true;
    }
    return false;
}

std::string albumTitleWithoutDiscSuffix(std::string_view title) {
    std::u16string result = platform::utf16FromUtf8(title);
    while (!result.empty() && std::iswspace(result.back())) result.pop_back();
    size_t end = result.size();
    if (end && (result[end - 1] == u')' || result[end - 1] == u']')) --end;
    const auto lowered = lower(result);
    size_t suffix = std::u16string::npos;
    for (size_t i = 0; i < end; ++i) {
        const auto folded = std::u16string_view(lowered).substr(i, end - i);
        const auto numbered = [&](size_t marker) {
            size_t n = marker;
            while (n < folded.size() && std::iswspace(folded[n])) ++n;
            const size_t first = n;
            while (n < folded.size() && folded[n] >= u'0' && folded[n] <= u'9') ++n;
            return n > first && n == folded.size();
        };
        const bool discSuffix = (folded.starts_with(u"cd") && numbered(2)) || (folded.starts_with(u"disc") && numbered(4)) ||
                                (folded.starts_with(u"disk") && numbered(4)) || (folded.starts_with(u"碟") && numbered(1));
        if ((i == 0 || std::iswspace(result[i - 1]) || result[i - 1] == u'(' || result[i - 1] == u'[') && discSuffix) {
            suffix = i;
            break;
        }
    }
    if (suffix == std::u16string::npos) return platform::utf8FromUtf16(result);
    while (suffix && std::iswspace(result[suffix - 1])) --suffix;
    if (suffix && (result[suffix - 1] == u'(' || result[suffix - 1] == u'[')) --suffix;
    result.resize(suffix);
    while (!result.empty() && std::iswspace(result.back())) result.pop_back();
    return platform::utf8FromUtf16(result);
}

} // namespace camel::server
