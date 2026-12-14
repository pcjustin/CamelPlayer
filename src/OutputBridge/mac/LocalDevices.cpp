// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// WASAPI, ASIO and Kernel Streaming are Windows'; the Mac plays through CoreAudio (CoreAudioOutput.cpp).

#include "OutputBridge/AsioOutput.h"
#include "OutputBridge/IOutput.h"
#include "OutputBridge/KsOutput.h"
#include "OutputBridge/WasapiOutput.h"

namespace camel::audio {
namespace {

[[noreturn]] void noDevice() {
    throw Error(ErrorCode::DeviceNotFound, "the Mac plays through CoreAudio");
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

} // namespace camel::audio
