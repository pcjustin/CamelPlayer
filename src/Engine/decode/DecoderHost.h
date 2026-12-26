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
