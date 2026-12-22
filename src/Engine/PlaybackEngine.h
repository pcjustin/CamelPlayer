// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The playback engine (docs/Plan.md §5.1, §16.2): a track's decoder, read by the Rust Engine through RustSession, which
// predecodes, converts and applies the DSP chain, to the output. All commands run in order on one control thread; the
// UI only posts commands and reads snapshots.
#pragma once
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Common/AudioTypes.h"
#include "Engine/decode/IDecoder.h"
#include "Engine/FormatRule.h"
#include "OutputBridge/DeviceWatcher.h"
#include "OutputBridge/IOutput.h"
#include "Common/settings/Settings.h"

namespace camel::audio {

enum class PlayState : uint8_t { Stopped, Playing, Paused };

struct EngineSnapshot {
    PlayState state = PlayState::Stopped;
    std::filesystem::path file;
    uint64_t position = 0; // frames handed to the device
    uint64_t total = 0;    // source->totalFrames, or an estimate while the decoder measures the length
    std::optional<SourceInfo> source;
    std::optional<AudioFormat> format;  // probed from the current file
    std::optional<DeviceFormat> output; // set while a stream is open
    std::optional<OutputPlan> plan;     // how the source reaches `output`, and what that means for the indicator
    std::optional<Md5State> md5;        // FLAC only; kept after the track ends until another file starts
    std::vector<uint64_t> damage;       // where the file gave silence for damage, in source frames; kept as md5 is
    Backend backend = Backend::Wasapi;
    DecoderKind decoder = DecoderKind::Sndfile; // for the current file; FLAC's choice before a file is known
    OutputStatus outputStatus;
    uint64_t underruns = 0;
    // Paused until a source read slower than it plays is buffered far enough ahead: about this many seconds left.
    std::optional<uint32_t> bufferingSeconds;
    // Playing with the decode ring full a moment ago or the files decoded to their end, so other reads from its storage
    // cannot starve it (docs/Plan.md §7.7).
    bool ahead = false;
    std::optional<ErrorCode> error; // last problem, shown until the next successful start
    std::string errorDetail;
    uint64_t trackEnds = 0;    // increments when a playback attempt ends on its own: natural end or a stopping failure
    uint64_t transitions = 0;  // increments when a queued file becomes the current one without reopening the device
    size_t queuedFiles = 0;    // queued files not yet audible (at most two)
    bool nextSlotFree = false; // another file may be queued now
    uint64_t revision = 0;     // increments on every change

    bool bitPerfect() const { return plan && plan->state == PipelineState::BitPerfect; }
};

using OutputFactory = std::function<std::unique_ptr<IOutput>(const Settings&)>;

class PlaybackEngine {
public:
    // `watcher` reports Windows default-device changes while WASAPI follows the default.
    explicit PlaybackEngine(const Settings& settings, OutputFactory factory = createOutput,
                            DeviceWatcherFactory watcher = watchDefaultRenderDevice);
    ~PlaybackEngine();
    PlaybackEngine(const PlaybackEngine&) = delete;
    PlaybackEngine& operator=(const PlaybackEngine&) = delete;

    // `decoder` overrides the per-format setting for this file; it must support the file's format. `gainDb` is its
    // ReplayGain, which the Server works out.
    // `afterEnd`: the previous file ended naturally, so the path explains a crossfade that could not happen.
    void openAndPlay(const std::filesystem::path& file, std::optional<DecoderKind> decoder = std::nullopt, double gainDb = 0.0,
                     bool afterEnd = false);
    // A manual change (docs/Plan.md §5.4): crossfades from where a PCM stream plays into `file`, which becomes the
    // current file at once and starts counting at its fade; otherwise opens it like openAndPlay.
    void crossfadeTo(const std::filesystem::path& file, std::optional<DecoderKind> decoder = std::nullopt, double gainDb = 0.0);
    // Selects a file without playing it (startup restore, docs/Plan.md §2); play() starts it.
    void load(const std::filesystem::path& file, std::optional<DecoderKind> decoder = std::nullopt, double gainDb = 0.0);
    void play();
    void pause();
    void togglePause();
    void stop();
    void seek(uint64_t frame);
    // Applies immediately: an open stream restarts from the current position (docs/Plan.md §2).
    void applySettings(const Settings& settings);
    // ASIO only: opens the driver's control panel. Blocks until the driver returns. Throws Error when the driver cannot
    // load, leaving playback as it was.
    bool showControlPanel();
    // Gapless: queues the file that follows the current one. True when it will play without reopening the device,
    // which needs the Rust Engine and the same negotiated output format; with crossfade on, another format is converted
    // to it. `crossfadeMs` is the fade into the file, 0 to follow gaplessly.
    bool queueNext(const std::filesystem::path& file, std::optional<DecoderKind> decoder = std::nullopt, double gainDb = 0.0,
                   uint32_t crossfadeMs = 0);
    // Withdraws the queued file; false when it is already committed and becomes current at its boundary.
    bool clearNext();
    // Also withdraws already decoded successors, preserving the audible track and position.
    void discardPreloads();

    EngineSnapshot snapshot() const;
    // Called on the engine thread after every change; keep it short (e.g. post to the UI thread).
    void setListener(std::function<void()> listener);
    // A member of the zone's group `group`, which counts as one zone where the engines' load is shared out
    // (Engine/SharedLoad.h); `leads` for the group's clock. Nothing while the engine plays alone.
    void setLoadGroup(const void* group, bool leads);

    // Blocks until every command posted so far has run.
    void waitIdle();
    // The same, calling `meanwhile` every `period` until then.
    void waitIdle(std::chrono::milliseconds period, const std::function<void()>& meanwhile);
    // Blocks until the state equals `s` or the timeout passes.
    bool waitForState(PlayState s, std::chrono::milliseconds timeout);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

// Tests only: a wait after each pass of the DSP stage, so that it falls behind as a too slow computer would.
void setDspStageDelayForTest(std::chrono::milliseconds delay);

} // namespace camel::audio
