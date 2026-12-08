// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace camel::platform {

struct PictureSize {
    unsigned width = 0, height = 0;
};

struct PictureArea {
    unsigned left = 0, top = 0;
    PictureSize size;
};

class Picture {
public:
    static std::unique_ptr<Picture> ofFileBytes(const std::vector<uint8_t>& bytesThatOutliveIt);
    static std::unique_ptr<Picture> ofBgraPixels(PictureSize size, const uint8_t* pixels);
    static std::unique_ptr<Picture> ofBgrPixels(PictureSize size, const uint8_t* pixels);

    ~Picture();
    Picture(const Picture&) = delete;
    Picture& operator=(const Picture&) = delete;

    PictureSize size() const;
    std::vector<uint8_t> jpegScaledTo(PictureSize size, const std::optional<PictureArea>& cutTo = std::nullopt) const;

private:
    struct State;
    explicit Picture(std::unique_ptr<State> state);

    std::unique_ptr<State> state_;
};

} // namespace camel::platform
