// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <taglib/aifffile.h>
#include <taglib/apefile.h>
#include <taglib/apeitem.h>
#include <taglib/apetag.h>
#include <taglib/commentsframe.h>
#include <taglib/dsdiffdiintag.h>
#include <taglib/dsdifffile.h>
#include <taglib/dsffile.h>
#include <taglib/fileref.h>
#include <taglib/flacfile.h>
#include <taglib/flacpicture.h>
#include <taglib/id3v1tag.h>
#include <taglib/id3v2header.h>
#include <taglib/id3v2tag.h>
#include <taglib/infotag.h>
#include <taglib/mp4file.h>
#include <taglib/mp4item.h>
#include <taglib/mp4itemfactory.h>
#include <taglib/mp4tag.h>
#include <taglib/mpegfile.h>
#include <taglib/synchronizedlyricsframe.h>
#include <taglib/textidentificationframe.h>
#include <taglib/tfilestream.h>
#include <taglib/tpropertymap.h>
#include <taglib/tvariant.h>
#include <taglib/urllinkframe.h>
#include <taglib/wavfile.h>
#include <taglib/xiphcomment.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "Common/AudioFormat.h"
#include "Server/Library/FileTags.h"

namespace taglibtags {

using camel::server::FileTagSection;
using Strings = std::vector<std::string>;

inline std::string utf8(const TagLib::String& text) {
    return text.to8Bit(true);
}

inline Strings utf8(const TagLib::StringList& list) {
    Strings out;
    for (const auto& text : list) out.push_back(utf8(text));
    return out;
}

inline bool leftOut(const std::string& name) {
    static constexpr std::array<std::string_view, 6> kLeftOut{"LYRICS",   "UNSYNCEDLYRICS", "METADATA_BLOCK_PICTURE",
                                                              "COVERART", "COVERARTMIME",   "PICTURE"};
    std::string key = name;
    std::ranges::transform(key, key.begin(), [](char c) { return c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c; });
    return key.starts_with("COVER ART") || std::ranges::find(kLeftOut, key) != kLeftOut.end();
}

inline void add(FileTagSection& section, std::string key, std::string field, Strings values) {
    if (std::ranges::all_of(values, &std::string::empty) || leftOut(key) || leftOut(field)) return;
    section.tags.push_back({std::move(key), std::move(field), std::move(values), std::nullopt});
}

inline FileTagSection id3v2Section(const TagLib::ID3v2::Tag& tag) {
    FileTagSection section{"ID3v2." + std::to_string(tag.header()->majorVersion()), {}};
    for (const auto* frame : tag.frameList()) {
        const auto id = frame->frameID();
        std::string key(id.data(), id.size());
        TagLib::PropertyMap properties;
        const auto* text = dynamic_cast<const TagLib::ID3v2::TextIdentificationFrame*>(frame);
        if (text) {
            if (const auto* user = dynamic_cast<const TagLib::ID3v2::UserTextIdentificationFrame*>(text))
                key += ":" + utf8(user->description());
            properties = text->asProperties();
        } else if (const auto* url = dynamic_cast<const TagLib::ID3v2::UrlLinkFrame*>(frame)) {
            if (const auto* user = dynamic_cast<const TagLib::ID3v2::UserUrlLinkFrame*>(url))
                key += ":" + utf8(user->description());
            properties = url->asProperties();
        } else if (const auto* comment = dynamic_cast<const TagLib::ID3v2::CommentsFrame*>(frame)) {
            if (!comment->description().isEmpty()) key += ":" + utf8(comment->description());
            properties = comment->asProperties();
        } else {
            continue;
        }
        for (const auto& [field, values] : properties) add(section, key, utf8(field), utf8(values));
        if (properties.isEmpty() && text) add(section, key, {}, utf8(text->fieldList()));
    }
    return section;
}

inline FileTagSection id3v1Section(const TagLib::ID3v1::Tag& tag) {
    FileTagSection section{"ID3v1", {}};
    for (const auto& [field, values] : tag.properties()) add(section, utf8(field), utf8(field), utf8(values));
    return section;
}

inline FileTagSection xiphSection(const TagLib::Ogg::XiphComment& comment) {
    FileTagSection section{"Vorbis comment", {}};
    for (const auto& [key, values] : comment.fieldListMap()) add(section, utf8(key), utf8(key), utf8(values));
    return section;
}

inline FileTagSection apeSection(const TagLib::APE::Tag& tag) {
    FileTagSection section{"APEv2", {}};
    for (const auto& [name, item] : tag.itemListMap()) {
        if (item.type() == TagLib::APE::Item::Binary) continue;
        TagLib::APE::Tag single;
        single.setItem(name, item);
        const auto properties = single.properties();
        add(section, utf8(item.key()), properties.isEmpty() ? std::string{} : utf8(properties.begin()->first),
            utf8(item.values()));
    }
    return section;
}

inline FileTagSection infoSection(const TagLib::RIFF::Info::Tag& tag) {
    FileTagSection section{"RIFF INFO", {}};
    for (const auto& [id, value] : tag.fieldListMap()) {
        TagLib::RIFF::Info::Tag single;
        single.setFieldText(id, value);
        const auto properties = single.properties();
        add(section, std::string(id.data(), id.size()), properties.isEmpty() ? std::string{} : utf8(properties.begin()->first),
            {utf8(value)});
    }
    return section;
}

inline FileTagSection mp4Section(const TagLib::MP4::Tag& tag) {
    using Type = TagLib::MP4::Item::Type;
    FileTagSection section{"MP4", {}};
    for (const auto& [name, item] : tag.itemMap()) {
        Strings values;
        switch (item.type()) {
        case Type::StringList:
            values = utf8(item.toStringList());
            break;
        case Type::Bool:
            values = {item.toBool() ? "1" : "0"};
            break;
        case Type::Int:
            values = {std::to_string(item.toInt())};
            break;
        case Type::Byte:
            values = {std::to_string(item.toByte())};
            break;
        case Type::UInt:
            values = {std::to_string(item.toUInt())};
            break;
        case Type::LongLong:
            values = {std::to_string(item.toLongLong())};
            break;
        case Type::IntPair: {
            const auto pair = item.toIntPair();
            values = {pair.second ? std::to_string(pair.first) + "/" + std::to_string(pair.second) : std::to_string(pair.first)};
            break;
        }
        default:
            continue;
        }
        const auto field = TagLib::MP4::ItemFactory::instance()->propertyKeyForName(name.data(TagLib::String::Latin1));
        add(section, utf8(name), utf8(field), std::move(values));
    }
    return section;
}

inline FileTagSection diinSection(const TagLib::DSDIFF::DIIN::Tag& tag) {
    FileTagSection section{"DIIN", {}};
    add(section, "DITI", "TITLE", {utf8(tag.title())});
    add(section, "DIAR", "ARTIST", {utf8(tag.artist())});
    return section;
}

inline std::vector<FileTagSection> sectionsOf(TagLib::File* file) {
    std::vector<FileTagSection> out;
    const auto keep = [&](FileTagSection section) {
        if (!section.tags.empty()) out.push_back(std::move(section));
    };
    if (auto* flac = dynamic_cast<TagLib::FLAC::File*>(file)) {
        if (flac->hasXiphComment()) keep(xiphSection(*flac->xiphComment()));
        if (flac->hasID3v2Tag()) keep(id3v2Section(*flac->ID3v2Tag()));
        if (flac->hasID3v1Tag()) keep(id3v1Section(*flac->ID3v1Tag()));
    } else if (auto* mpeg = dynamic_cast<TagLib::MPEG::File*>(file)) {
        if (mpeg->hasID3v2Tag()) keep(id3v2Section(*mpeg->ID3v2Tag()));
        if (mpeg->hasAPETag()) keep(apeSection(*mpeg->APETag()));
        if (mpeg->hasID3v1Tag()) keep(id3v1Section(*mpeg->ID3v1Tag()));
    } else if (auto* ape = dynamic_cast<TagLib::APE::File*>(file)) {
        if (ape->hasAPETag()) keep(apeSection(*ape->APETag()));
        if (ape->hasID3v1Tag()) keep(id3v1Section(*ape->ID3v1Tag()));
    } else if (auto* mp4 = dynamic_cast<TagLib::MP4::File*>(file)) {
        if (mp4->hasMP4Tag()) keep(mp4Section(*mp4->tag()));
    } else if (auto* wav = dynamic_cast<TagLib::RIFF::WAV::File*>(file)) {
        if (wav->hasInfoTag()) keep(infoSection(*wav->InfoTag()));
        if (wav->hasID3v2Tag()) keep(id3v2Section(*wav->ID3v2Tag()));
    } else if (auto* aiff = dynamic_cast<TagLib::RIFF::AIFF::File*>(file)) {
        if (aiff->hasID3v2Tag()) keep(id3v2Section(*aiff->tag()));
    } else if (auto* dsf = dynamic_cast<TagLib::DSF::File*>(file)) {
        if (dsf->tag()) keep(id3v2Section(*dsf->tag()));
    } else if (auto* dff = dynamic_cast<TagLib::DSDIFF::File*>(file)) {
        if (dff->hasDIINTag()) keep(diinSection(*dff->DIINTag()));
        if (dff->hasID3v2Tag()) keep(id3v2Section(*dff->ID3v2Tag()));
    }
    return out;
}

inline TagLib::ID3v2::Tag* id3Of(TagLib::File* file) {
    if (auto* mpeg = dynamic_cast<TagLib::MPEG::File*>(file)) return mpeg->ID3v2Tag();
    if (auto* wav = dynamic_cast<TagLib::RIFF::WAV::File*>(file)) return wav->ID3v2Tag();
    if (auto* aiff = dynamic_cast<TagLib::RIFF::AIFF::File*>(file)) return aiff->tag();
    if (auto* dsf = dynamic_cast<TagLib::DSF::File*>(file)) return dsf->tag();
    if (auto* dff = dynamic_cast<TagLib::DSDIFF::File*>(file)) return dff->ID3v2Tag();
    return nullptr;
}

inline std::optional<uint8_t> pictureType(const TagLib::String& name) {
    if (name.isEmpty()) return std::nullopt;
    return uint8_t(TagLib::FLAC::Picture::typeFromString(name));
}

inline std::optional<camel::server::FileTags> read(const std::filesystem::path& path, camel::audio::AudioFormat format) {
    using camel::audio::AudioFormat;
    char header[8]{};
    std::ifstream(path, std::ios::binary).read(header, sizeof(header));
    TagLib::FileStream stream(path.c_str(), true);
    std::unique_ptr<TagLib::File> file;
    switch (format) {
    case AudioFormat::Flac:
        file = std::make_unique<TagLib::FLAC::File>(&stream);
        break;
    case AudioFormat::Wav:
    case AudioFormat::Dts:
    case AudioFormat::Adpcm:
        file = std::make_unique<TagLib::RIFF::WAV::File>(&stream);
        break;
    case AudioFormat::Aiff:
        file = std::make_unique<TagLib::RIFF::AIFF::File>(&stream);
        break;
    case AudioFormat::Alac:
        file = std::make_unique<TagLib::MP4::File>(&stream);
        break;
    case AudioFormat::Mp3:
        file = std::make_unique<TagLib::MPEG::File>(&stream);
        break;
    case AudioFormat::Ape:
        file = std::make_unique<TagLib::APE::File>(&stream);
        break;
    case AudioFormat::Aac:
        if (memcmp(header + 4, "ftyp", 4) == 0) file = std::make_unique<TagLib::MP4::File>(&stream);
        break;
    case AudioFormat::Dsd:
        if (memcmp(header, "DSD ", 4) == 0)
            file = std::make_unique<TagLib::DSF::File>(&stream);
        else
            file = std::make_unique<TagLib::DSDIFF::File>(&stream);
        break;
    }
    camel::server::FileTags out;
    if (!file) return out;
    if (!file->isValid()) return std::nullopt;
    for (const auto& [key, values] : file->properties()) out.properties[utf8(key)] = utf8(values);
    out.sections = sectionsOf(file.get());
    out.picture = file->complexPropertyKeys().contains("PICTURE");
    for (const auto& picture : file->complexProperties("PICTURE")) {
        const auto bytes = picture.value("data").toByteVector();
        out.pictures.push_back({pictureType(picture.value("pictureType").toString()), {bytes.begin(), bytes.end()}});
    }
    if (auto* flac = dynamic_cast<TagLib::FLAC::File*>(file.get()); flac && flac->hasXiphComment()) {
        auto* comments = flac->xiphComment();
        out.picture = out.picture || !comments->pictureList().isEmpty() || comments->contains("COVERART");
        for (const auto* picture : comments->pictureList()) {
            const auto bytes = picture->data();
            const auto type = pictureType(TagLib::FLAC::Picture::typeToString(picture->type()));
            out.pictures.push_back({type, {bytes.begin(), bytes.end()}});
        }
        const auto& fields = comments->fieldListMap();
        if (const auto coverArt = fields.find("COVERART"); coverArt != fields.end())
            for (const auto& encoded : coverArt->second) {
                const auto bytes = TagLib::ByteVector::fromBase64(encoded.data(TagLib::String::Latin1));
                out.pictures.push_back({std::nullopt, {bytes.begin(), bytes.end()}});
            }
    }
    if (auto* id3 = id3Of(file.get()); id3 && id3->frameListMap().contains("SYLT"))
        for (auto* frame : id3->frameListMap()["SYLT"])
            if (const auto* sylt = dynamic_cast<TagLib::ID3v2::SynchronizedLyricsFrame*>(frame)) {
                camel::server::TimedLyrics lyrics;
                lyrics.inMilliseconds = sylt->timestampFormat() == TagLib::ID3v2::SynchronizedLyricsFrame::AbsoluteMilliseconds;
                for (const auto& text : sylt->synchedText()) lyrics.lines.emplace_back(text.time, utf8(text.text));
                out.timedLyrics.push_back(std::move(lyrics));
            }
    return out;
}

inline uint32_t bitrateKbps(const std::filesystem::path& path) {
    const TagLib::FileRef ref(path.c_str(), true);
    const auto* audio = ref.isNull() ? nullptr : ref.audioProperties();
    return audio ? uint32_t(std::max(0, audio->bitrate())) : 0;
}

} // namespace taglibtags
