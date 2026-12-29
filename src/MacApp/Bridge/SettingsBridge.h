// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

#include "Common/util/DataMove.h"
#include "Server/Api/ServerApi.h"
#include "Server/Playback/Outputs.h"

namespace camel::mac {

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
std::string hqplayerAddress(std::string host, const std::string& port);
inline bool isPort(const std::string& port) {
    return !hqplayerAddress({}, port).empty();
}
int32_t groupDelay(const server::SettingsDto& settings, Backend backend, const std::string& id);
server::SettingsDto withGroupDelay(const server::SettingsDto& settings, Backend backend, const std::string& id, int32_t ms);

server::SettingsDto withDspOf(const server::SettingsDto& settings, const server::SettingsDto& from);
server::SettingsDto withoutDsp(const server::SettingsDto& settings);
server::SettingsDto withDspOff(const server::SettingsDto& settings);
server::SettingsDto withDspMoved(const server::SettingsDto& settings, audio::DspNode node, bool down);
server::SettingsDto withDefaultDspOrder(const server::SettingsDto& settings);
bool dspOrderIsDefault(const server::SettingsDto& settings);
struct DspSummary {
    std::string key;
    double attenuationDb = 0.0;
};
DspSummary dspSummary(const server::SettingsDto& settings, uint32_t rate);

struct EqResponse {
    std::vector<double> leftDb, rightDb;
};
inline constexpr int kMaxEqBands = int(EqSettings::kMaxUiBands);
EqResponse eqResponse(const EqSettings& eq, uint32_t rate);
server::SettingsDto withEqPreset(const server::SettingsDto& settings, const std::string& name, const std::vector<EqBand>& bands);
struct EqImport {
    server::SettingsDto settings;
    bool read = false;
    std::vector<int> held, dropped;
};
EqImport importEq(const server::SettingsDto& settings, const std::string& file);
std::string eqText(const EqSettings& eq, uint32_t rate);

using SampleChoice = std::optional<audio::SampleType>;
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

server::SettingsDto pageReset(const server::SettingsDto& settings, SettingsPage page);
server::SettingsDto outputReset(const server::SettingsDto& settings, Backend backend, const std::string& id,
                                const server::DeviceCatalog& devices);
server::SettingsDto outputsReset(const server::SettingsDto& settings, const server::DeviceCatalog& devices);

struct DataSizes {
    uint64_t library = 0, covers = 0, settings = 0, logs = 0, all = 0;
};
DataSizes dataSizes();
struct MoveCheck {
    DataMoveRefusal refusal = DataMoveRefusal::None;
    bool holdsData = false;
};
MoveCheck checkMove(const std::string& folder);
bool leaveMove(const std::string& folder);
bool leaveReset();
std::string dataFolderChosen();
std::string moveLeft(const std::string& data);
struct MoveDone {
    std::string failure;
    std::string log;
};
MoveDone moveData(const std::string& data, const std::string& to);
std::string carryOutReset(const std::string& data);

} // namespace camel::mac
