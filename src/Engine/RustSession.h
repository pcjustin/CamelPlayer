// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// One playback session on the Rust Engine through its versioned C ABI (docs/Engine-Bridge-ABI.md).
// The engine is created for one negotiated output format; seek or a format change opens a new session.
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

#include "Common/AudioTypes.h"
#include "Common/DecoderKind.h"
#include "Common/settings/Settings.h"
#include "Engine/EngineAbi.h"
#include "Engine/FormatRule.h"
#include "Engine/decode/DecoderHost.h"

namespace camel::audio {

struct DspChain;

// How a track follows the one before it (docs/Plan.md §5.4): crossfaded over `ms`, or gaplessly for 0, and whether it
// may be converted to the session's output format, which a crossfade permits.
struct TrackFade {
    uint32_t ms = 0;
    bool convert = false;
};

class RustSession {
public:
    // Whether the Engine may resample, downmix or reduce depth, and with which soxr filter.
    struct Conversion {
        bool allow = false;
        ResampleFilter filter;
        bool allowDsd = false;   // DSD to PCM, or to a lower DSD rate
        uint32_t modulation = 0; // 5 or 7: every source modulated to the DSD stream by that order
    };

    // Loads `path` with `decoder` for output `format`, positioned at `startFrame`. `dsd` makes the stream native DSD or
    // DoP. The Engine predecodes up to `predecodeSeconds` (within its memory limit). `gainDb` is the track's ReplayGain.
    // `opened`, a decoder `decoder` has opened on `path` and not read, is used rather than opening the file again.
    // Throws Error on failure.
    RustSession(const std::filesystem::path& path, DecoderKind decoder, const DeviceFormat& format, uint64_t startFrame,
                Conversion conversion, DsdPath dsd = DsdPath::None, uint32_t predecodeSeconds = 10, double gainDb = 0.0,
                std::unique_ptr<IDecoder> opened = nullptr);
    ~RustSession();
    RustSession(const RustSession&) = delete;
    RustSession& operator=(const RustSession&) = delete;

    void play();
    void pause();

    enum class Prefill : uint8_t { Decoded, Full, End };
    // Decode worker only. Throws Error when decoding fails.
    Prefill prefill(uint64_t& frames);
    // DSP worker only: the device frames prepared, 0 when the device ring is full or nothing is decoded. Throws Error
    // when processing fails.
    uint64_t process();
    // Heard within the DSP lead, faded in; a chain with nothing that changes the signal keeps playback bit-perfect.
    // Its impulse response must be at the output rate.
    void setDsp(const DspChain& chain);

    struct Rendered {
        size_t frames = 0;
        bool ended = false; // end of stream reached and fully drained
        bool underrun = false;
        bool behind = false; // short while decoded audio waited: the DSP stage did not keep up
        bool fault = false;  // the engine stopped after a decode failure
    };
    // Output callback only; never blocks or allocates. A raw DSD stream fills all `frames` (silence after the audio).
    Rendered render(uint8_t* destination, size_t frames, size_t bytesPerFrame) noexcept;

    // The output bridge's estimate of what the listener hears now.
    void reportAudible(uint64_t frame);

    // Gapless: the next track plays without reopening the device. False when it does not decode to this session's
    // output format or cannot be opened; playback then ends normally after the current track.
    bool queueNext(const std::filesystem::path& path, DecoderKind decoder, double gainDb = 0.0, TrackFade fade = {});
    // A manual change while playing: crossfades from where playback is into `path`, which becomes current at the fade.
    // False when the Engine cannot mix the two; the caller then opens the track instead.
    bool crossfadeTo(const std::filesystem::path& path, DecoderKind decoder, double gainDb, TrackFade fade);
    // False once decoding has moved on to the queued track; it then becomes current at its boundary.
    bool clearNext();

    struct Transitions {
        uint64_t count = 0;         // queued tracks that have become audible
        uint64_t trackPosition = 0; // frames of the current track handed to the device
        bool nextQueued = false;    // a queued track still waits in the slot; another may be queued only when false
    };
    // Safe on the output callback thread.
    Transitions transitions() const noexcept;
    // The transition count at which the track being decoded becomes audible; after crossfadeTo, the new track's.
    uint64_t decodingTrack() const noexcept;

    // In source frames of the file being decoded, which is the audible one until the decoder moves on to a queued one.
    struct Buffered {
        uint64_t decoded = 0;
        uint64_t submitted = 0; // handed to the device
        uint64_t total = 0;     // of the audible file
    };
    Buffered buffered() const noexcept;

    // For the audible track, even while the decoder already reads the queued one.
    Md5State md5State() const noexcept;
    // Where the audible track gave silence for damage: the first source frame of each stretch.
    std::vector<uint64_t> damage() const;
    // The audible track's length in source frames, 0 while unknown; a decoder may learn it while the track plays.
    uint64_t totalFrames() const noexcept;

private:
    CamelCommandStampV1 nextCommand();

    CamelEngine* engine_ = nullptr;
    OpenedDecoder opened_;
    CamelDecoderHostV1 host_{};
    CamelCommandStampV1 command_{};
    bool raw_ = false;           // DoP or native DSD
    uint64_t unitsPerFrame_ = 1; // render units per device frame: 8 DSD samples per native byte frame
};

} // namespace camel::audio
