// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// What the Mac's settings window works out of the settings and the data folder (docs/Plan.md §8.2, §17.7). Nothing here
// throws, as ServerBridge.h says.
#pragma once

#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

#include "Common/util/DataMove.h"
#include "Server/Api/ServerApi.h"
#include "Server/Playback/Outputs.h"

namespace camel::mac {

// `settings` with the parameters of that output where the one in use has its own, for its dialog to show and change; and
// `settings` with what the dialog made of them.
server::SettingsDto outputSettings(const server::SettingsDto& settings, Backend backend, const std::string& id,
                                   const server::DeviceCatalog& devices);
server::SettingsDto withOutputSettings(const server::SettingsDto& settings, const server::SettingsDto& edited, Backend backend,
                                       const std::string& id, const server::DeviceCatalog& devices);
server::SettingsDto withOutputEnabled(const server::SettingsDto& settings, const server::OutputRow& row, bool enabled,
                                      const server::DeviceCatalog& devices);
server::SettingsDto withOutputName(const server::SettingsDto& settings, const server::OutputRow& row, const std::string& name,
                                   const server::DeviceCatalog& devices);
server::SettingsDto withHQPlayer(const server::SettingsDto& settings, const std::string& address,
                                 const server::DeviceCatalog& devices);
// The address of an HQPlayer as typed, no host meaning this computer; empty for what is none.
std::string hqplayerAddress(std::string host, const std::string& port);
inline bool isPort(const std::string& port) {
    return !hqplayerAddress({}, port).empty();
}
int32_t groupDelay(const server::SettingsDto& settings, Backend backend, const std::string& id);
server::SettingsDto withGroupDelay(const server::SettingsDto& settings, Backend backend, const std::string& id, int32_t ms);

// `settings` with the DSP of the output in use in `from`, the EQ presets staying.
server::SettingsDto withDspOf(const server::SettingsDto& settings, const server::SettingsDto& from);
server::SettingsDto withoutDsp(const server::SettingsDto& settings);
// `node` a place up or down in the DSP's order.
server::SettingsDto withDspMoved(const server::SettingsDto& settings, audio::DspNode node, bool down);
server::SettingsDto withDefaultDspOrder(const server::SettingsDto& settings);
bool dspOrderIsDefault(const server::SettingsDto& settings);
// The resource key of what the DSP does to a track at `rate`, and the dB it takes off for it; reads the impulse response.
struct DspSummary {
    std::string key;
    double attenuationDb = 0.0;
};
DspSummary dspSummary(const server::SettingsDto& settings, uint32_t rate);

// What the EQ's bands do at `rate` to 256 frequencies from 20 Hz to 20 kHz, evenly spaced as they are heard, also while it
// is off.
struct EqResponse {
    std::vector<double> leftDb, rightDb;
};
inline constexpr int kMaxEqBands = int(EqSettings::kMaxUiBands);
EqResponse eqResponse(const EqSettings& eq, uint32_t rate);
// `settings` with `bands` saved as the preset `name`, in place of one of that name, and chosen.
server::SettingsDto withEqPreset(const server::SettingsDto& settings, const std::string& name, const std::vector<EqBand>& bands);
// `settings` playing the filters of an Equalizer APO text, with the numbers of the lines held to the EQ's limits and of those
// left out; not `read` when it holds none.
struct EqImport {
    server::SettingsDto settings;
    bool read = false;
    std::vector<int> held, dropped;
};
EqImport importEq(const server::SettingsDto& settings, const std::string& file);
std::string eqText(const EqSettings& eq, uint32_t rate);

// The choices of the output settings, which Swift cannot read from their arrays.
using Choices = std::vector<uint32_t>;
inline Choices fixedRates() {
    return {std::begin(kFixedRates), std::end(kFixedRates)};
}
inline Choices upsamplingMultiples() {
    return {std::begin(kUpsamplingMultiples), std::end(kUpsamplingMultiples)};
}
inline Choices modulatorOrders() {
    return {std::begin(kModulatorOrders), std::end(kModulatorOrders)};
}
inline Choices dsdMultiples() {
    return {std::begin(kDsdUpsamplingMultiples), std::end(kDsdUpsamplingMultiples)};
}
inline Choices dsdSetRates() {
    return {std::begin(kDsdSetRates), std::end(kDsdSetRates)};
}
inline Choices maxDsdRates() {
    return {std::begin(kMaxDsdRates), std::end(kMaxDsdRates)};
}
inline Choices dsdPcmRates() {
    return {std::begin(kDsdPcmRates), std::end(kDsdPcmRates)};
}

std::vector<audio::DecoderKind> decoders(audio::AudioFormat format);
audio::DecoderKind decoder(const server::SettingsDto& settings, audio::AudioFormat format);
server::SettingsDto withDecoder(const server::SettingsDto& settings, audio::AudioFormat format, audio::DecoderKind decoder);

server::SettingsDto playbackReset(const server::SettingsDto& settings);
server::SettingsDto interfaceReset(const server::SettingsDto& settings);

struct DataSizes {
    uint64_t library = 0, covers = 0, settings = 0, logs = 0, all = 0;
};
DataSizes dataSizes();
// What moving the data to `folder` would come to. A folder that holds only how Finder shows it is emptied of that.
struct MoveCheck {
    DataMoveRefusal refusal = DataMoveRefusal::None;
    bool holdsData = false;
};
MoveCheck checkMove(const std::string& folder);
// Left for the next start, which carries them out before the Server opens; false when that could not be noted.
bool leaveMove(const std::string& folder);
bool leaveReset();
// The data folder chosen in Settings › Reset and data; empty for the usual one.
std::string dataFolderChosen();
// The folder a move was left for; empty for none.
std::string moveLeft(const std::string& data);
struct MoveDone {
    std::string failure; // why the data stays where it was
    std::string log;
};
// Moves the data in `data` to `to`, or uses the data `to` already holds.
MoveDone moveData(const std::string& data, const std::string& to);
// Empties `data` when a reset was left there; returns what to log.
std::string carryOutReset(const std::string& data);

} // namespace camel::mac
