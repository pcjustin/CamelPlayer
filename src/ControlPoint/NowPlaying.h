// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>

#include "Common/AudioFormat.h"
#include "Common/AudioTypes.h"
#include "FormatText.h"
#include "Server/Api/ServerApi.h"

namespace ui {

inline std::wstring nowPlayingFormat(camel::audio::AudioFormat format, const camel::audio::SourceInfo& source,
                                     std::optional<uint32_t> bitrateKbps) {
    constexpr int64_t kDsdSamplesPerDecodedFrame = 8;
    const int64_t frames = source.sampleRate;
    return formatText(format, format == camel::audio::AudioFormat::Dsd ? frames * kDsdSamplesPerDecodedFrame : frames,
                      source.bitsPerSample, bitrateKbps);
}

enum class NowPlayingState : uint8_t { Closed, Open, FullScreen };

inline std::optional<NowPlayingState> afterEscape(NowPlayingState state) {
    switch (state) {
    case NowPlayingState::FullScreen:
        return NowPlayingState::Open;
    case NowPlayingState::Open:
        return NowPlayingState::Closed;
    case NowPlayingState::Closed:
        break;
    }
    return std::nullopt;
}

enum class NowPlayingLayout : uint8_t { Details, Split, LyricsOnly };

constexpr double kNowPlayingSplitWidth = 760;

inline NowPlayingLayout nowPlayingLayout(bool lyricsShown, bool hasLyrics, double width) {
    if (!lyricsShown || !hasLyrics) return NowPlayingLayout::Details;
    return width < kNowPlayingSplitWidth ? NowPlayingLayout::LyricsOnly : NowPlayingLayout::Split;
}

enum class NowPlayingBackdrop : uint8_t { Cover, ArtistPicture };

inline NowPlayingBackdrop nowPlayingBackdrop(NowPlayingLayout layout, bool hasArtistPicture) {
    return layout == NowPlayingLayout::Details && hasArtistPicture ? NowPlayingBackdrop::ArtistPicture
                                                                   : NowPlayingBackdrop::Cover;
}

inline std::optional<camel::server::QueueEntry> upNext(const camel::server::QueueSnapshot& queue) {
    if (!queue.upcomingEntryId) return std::nullopt;
    const auto next = std::ranges::find(queue.entries, *queue.upcomingEntryId, &camel::server::QueueEntry::id);
    if (next == queue.entries.end()) return std::nullopt;
    return *next;
}

} // namespace ui
