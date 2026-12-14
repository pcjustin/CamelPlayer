// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// ponytail: the Mac has no local device output until MAC-R07's CoreAudio output replaces this file.

#include "OutputBridge/AsioOutput.h"
#include "OutputBridge/CoreAudioOutput.h"
#include "OutputBridge/DeviceWatcher.h"
#include "OutputBridge/IOutput.h"
#include "OutputBridge/KsOutput.h"
#include "OutputBridge/WasapiOutput.h"

namespace camel::audio {
namespace {

struct NoWatch final : DeviceWatcher {};

[[noreturn]] void noDevice() {
    throw Error(ErrorCode::DeviceNotFound, "this Mac has no local audio output yet");
}

} // namespace

std::vector<DeviceEntry> listWasapiDevices() {
    return {};
}

std::string defaultWasapiDevice() {
    return {};
}

std::vector<DeviceEntry> listAsioDrivers() {
    return {};
}

std::vector<DeviceEntry> listKsPins() {
    return {};
}

std::vector<DeviceEntry> listCoreAudioDevices() {
    return {};
}

std::string defaultCoreAudioDevice() {
    return {};
}

std::unique_ptr<IOutput> createCoreAudioOutput(const CoreAudioSettings&) {
    noDevice();
}

std::unique_ptr<IOutput> createWasapiOutput(const WasapiSettings&) {
    noDevice();
}

std::unique_ptr<IOutput> createAsioOutput(const AsioSettings&) {
    noDevice();
}

std::unique_ptr<IOutput> createKsOutput(const KsSettings&) {
    noDevice();
}

bool showAsioControlPanel(IOutput*) {
    return false;
}

std::unique_ptr<DeviceWatcher> watchDefaultRenderDevice(std::function<void()>) {
    return std::make_unique<NoWatch>();
}

std::unique_ptr<DeviceWatcher> watchAudioDevices(std::function<void()>) {
    return std::make_unique<NoWatch>();
}

} // namespace camel::audio
