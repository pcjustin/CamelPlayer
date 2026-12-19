// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// CoreAudio exclusive (hog mode) and shared (docs/Plan.md §17.7, docs/Task-breakdown.md MAC-R07).
#pragma once
#include "Common/settings/Settings.h"
#include "OutputBridge/IOutput.h"
#include "OutputBridge/OwnVolume.h"

namespace camel::audio {

std::unique_ptr<IOutput> createCoreAudioOutput(const CoreAudioSettings& s);

// The volume of the device with this UID, or null where it is not connected or has none that can be set.
std::unique_ptr<OwnVolume> openCoreAudioVolume(const std::string& deviceId);

} // namespace camel::audio
