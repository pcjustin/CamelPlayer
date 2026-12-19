// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "OutputBridge/CoreAudioOutput.h"

namespace camel::audio {

std::vector<DeviceEntry> listCoreAudioDevices() {
    return {};
}

std::string defaultCoreAudioDevice() {
    return {};
}

std::unique_ptr<IOutput> createCoreAudioOutput(const CoreAudioSettings&) {
    throw Error(ErrorCode::DeviceNotFound, "CoreAudio is the Mac's");
}

std::unique_ptr<OwnVolume> openCoreAudioVolume(const std::string&) {
    return nullptr;
}

} // namespace camel::audio
