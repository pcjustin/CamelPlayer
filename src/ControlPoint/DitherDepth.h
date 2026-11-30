// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <algorithm>
#include <cstdint>

#include "Common/AudioTypes.h"

namespace ui {

// The depth the engine dithers a resampled, downmixed or reduced integer source to, as the signal path names it: the
// device's, at most 24 bits, or the source's when deeper and the device takes it (Converter::new in convert.rs).
inline uint32_t ditheredBits(uint32_t sourceBits, camel::audio::SampleType device) {
    const uint32_t deviceBits = camel::audio::validBits(device);
    return std::max(std::min(deviceBits, 24u), std::min(sourceBits, deviceBits));
}

} // namespace ui
