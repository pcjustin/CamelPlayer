// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Library/FileTags.h"

#include <cstring>
#include <stdexcept>

#include "Engine/decode/TagBytes.h"

namespace camel::server {

namespace {

class Fields {
public:
    explicit Fields(const std::vector<uint8_t>& bytes) : bytes_(bytes) {}

    uint32_t number() {
        if (bytes_.size() - at_ < 4) throw std::runtime_error("the tags end early");
        uint32_t value = 0;
        std::memcpy(&value, bytes_.data() + at_, 4);
        at_ += 4;
        return value;
    }

    template <typename Bytes> Bytes bytes() {
        const size_t length = number();
        if (bytes_.size() - at_ < length) throw std::runtime_error("the tags end early");
        const auto* first = bytes_.data() + at_;
        at_ += length;
        return Bytes(first, first + length);
    }

    std::string text() { return bytes<std::string>(); }

    std::vector<std::string> texts() {
        std::vector<std::string> out(number());
        for (auto& text : out) text = this->text();
        return out;
    }

private:
    const std::vector<uint8_t>& bytes_;
    size_t at_ = 0;
};

std::optional<FileTags> tagsOf(const std::optional<std::vector<uint8_t>>& bytes) {
    if (!bytes) return std::nullopt;
    Fields fields(*bytes);
    FileTags tags;
    for (uint32_t left = fields.number(); left; --left) {
        auto key = fields.text();
        tags.properties[std::move(key)] = fields.texts();
    }
    tags.sections.resize(fields.number());
    for (auto& section : tags.sections) {
        section.format = fields.text();
        section.tags.resize(fields.number());
        for (auto& tag : section.tags) {
            tag.key = fields.text();
            tag.field = fields.text();
            tag.values = fields.texts();
        }
    }
    tags.picture = fields.number() != 0;
    tags.pictures.resize(fields.number());
    for (auto& picture : tags.pictures) {
        if (const uint32_t type = fields.number(); type != UINT32_MAX) picture.type = uint8_t(type);
        picture.bytes = fields.bytes<std::vector<uint8_t>>();
    }
    tags.timedLyrics.resize(fields.number());
    for (auto& lyrics : tags.timedLyrics) {
        lyrics.inMilliseconds = fields.number() != 0;
        lyrics.lines.resize(fields.number());
        for (auto& [time, line] : lyrics.lines) {
            time = fields.number();
            line = fields.text();
        }
    }
    tags.audioBytes = fields.number();
    tags.audioBytes |= uint64_t(fields.number()) << 32;
    return tags;
}

} // namespace

std::optional<FileTags> readFileTags(const std::filesystem::path& path, audio::AudioFormat format, bool pictures,
                                     const std::function<bool(size_t)>& allowed) {
    return tagsOf(audio::tagBytes(path, format, pictures, allowed));
}

std::optional<FileTags> readFileTags(std::span<const uint8_t> file, audio::AudioFormat format, bool pictures) {
    return tagsOf(audio::tagBytes(file, format, pictures));
}

} // namespace camel::server
