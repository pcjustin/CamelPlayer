// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#include <filesystem>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "Engine/EngineAbi.h"
#include "Engine/decode/IDecoder.h"

namespace camel::audio {

// A decoder already open on `path`, which the host's first open of `path` takes rather than opening the file again; and
// the track the host opened last and has not closed, which a track opened after it plays on from without a gap, unless a
// crossfade opens it.
struct OpenedDecoder {
    std::unique_ptr<IDecoder> decoder;
    std::filesystem::path path;
    std::mutex mutex;
    std::vector<std::pair<IDecoder*, std::filesystem::path>> open;
    bool crossfading = false;
};

// `opened`, when given, outlives the host.
CamelDecoderHostV1 makeDecoderHostV1(OpenedDecoder* opened = nullptr);

} // namespace camel::audio
