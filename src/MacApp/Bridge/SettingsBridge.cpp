// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "MacApp/Bridge/SettingsBridge.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>

#include "Common/platform/Environment.h"
#include "Common/platform/Folders.h"
#include "Common/platform/Paths.h"
#include "Common/settings/EqText.h"
#include "Common/settings/Settings.h"
#include "Common/util/FolderWalk.h"
#include "Engine/Dsp.h"
#include "Engine/ImpulseResponse.h"
#include "Server/Network/HQPlayer.h"

namespace camel::mac {

namespace {

constexpr char kResetPending[] = "reset-pending";

template <class Edit> server::SettingsDto edited(const server::SettingsDto& settings, const Edit& edit) {
    Settings changed = server::nativeSettings(settings);
    edit(changed);
    return server::settingsDto(changed);
}

} // namespace

server::SettingsDto outputSettings(const server::SettingsDto& settings, Backend backend, const std::string& id,
                                   const server::DeviceCatalog& devices) {
    return server::settingsDto(server::withOutputParameters(server::nativeSettings(settings), backend, id, devices));
}

server::SettingsDto withOutputSettings(const server::SettingsDto& settings, const server::SettingsDto& changed, Backend backend,
                                       const std::string& id, const server::DeviceCatalog& devices) {
    return edited(settings,
                  [&](Settings& s) { server::keepOutputParameters(s, server::nativeSettings(changed), backend, id, devices); });
}

server::SettingsDto withOutputEnabled(const server::SettingsDto& settings, const server::OutputRow& row, bool enabled,
                                      const server::DeviceCatalog& devices) {
    return edited(settings, [&](Settings& s) { server::setOutputEnabled(s, row.backend, row.id, enabled, devices); });
}

server::SettingsDto withOutputName(const server::SettingsDto& settings, const server::OutputRow& row, const std::string& name,
                                   const server::DeviceCatalog& devices) {
    return edited(settings, [&](Settings& s) { server::renameOutput(s, row.backend, row.id, name, devices); });
}

server::SettingsDto withHQPlayer(const server::SettingsDto& settings, const std::string& address,
                                 const server::DeviceCatalog& devices) {
    return edited(settings, [&](Settings& s) {
        std::string host;
        uint16_t port = 0;
        if (server::hqplayer::splitAddress(address, host, port)) server::addHQPlayer(s, address, host, devices);
    });
}

std::string hqplayerAddress(std::string host, const std::string& port) {
    if (host.empty()) host = "localhost";
    if (host.find(':') != std::string::npos && !host.starts_with('[')) host = "[" + host + "]";
    std::string splitHost;
    uint16_t splitPort = 0;
    if (!server::hqplayer::splitAddress(host + ":" + port, splitHost, splitPort)) return {};
    return server::hqplayer::addressOf(splitHost, splitPort);
}

int32_t groupDelay(const server::SettingsDto& settings, Backend backend, const std::string& id) {
    const auto found =
        std::ranges::find_if(settings.outputs, [&](const SavedOutput& o) { return o.backend == backend && o.id == id; });
    return found == settings.outputs.end() ? 0 : found->groupDelayMs;
}

server::SettingsDto withGroupDelay(const server::SettingsDto& settings, Backend backend, const std::string& id, int32_t ms) {
    return edited(settings, [&](Settings& s) { server::setGroupDelay(s, backend, id, ms); });
}

server::SettingsDto withDspOf(const server::SettingsDto& settings, const server::SettingsDto& from) {
    return edited(settings, [&](Settings& s) { setOutputDsp(s, outputDsp(server::nativeSettings(from))); });
}

server::SettingsDto withoutDsp(const server::SettingsDto& settings) {
    return edited(settings, [](Settings& s) { setOutputDsp(s, {}); });
}

server::SettingsDto withDspMoved(const server::SettingsDto& settings, audio::DspNode node, bool down) {
    auto changed = settings;
    auto& order = changed.dspOrder;
    const auto at = std::ranges::find(order, node);
    if (at == order.end() || (down ? at + 1 == order.end() : at == order.begin())) return changed;
    std::iter_swap(at, down ? at + 1 : at - 1);
    return changed;
}

server::SettingsDto withDefaultDspOrder(const server::SettingsDto& settings) {
    auto changed = settings;
    changed.dspOrder = audio::kDefaultDspOrder;
    return changed;
}

bool dspOrderIsDefault(const server::SettingsDto& settings) {
    return settings.dspOrder == audio::kDefaultDspOrder;
}

DspSummary dspSummary(const server::SettingsDto& settings, uint32_t rate) {
    const bool convolves = settings.convolution.enabled && !settings.convolution.file.empty();
    // The software volume and ReplayGain change the level whatever the chain does.
    const bool levelled = volumeDb(settings.volume) != 0.0 || settings.replayGain.mode != ReplayGainMode::Off;
    if (!settings.eq.enabled && !settings.crossfeed.enabled && !settings.mono && !convolves)
        return {levelled ? "Dsp_OffLevelled" : "Dsp_Off"};
    audio::Impulse impulse;
    if (convolves) try {
            impulse = audio::loadImpulse(pathFromUtf8(settings.convolution.file), rate).impulse;
        } catch (const std::exception&) { // the chain goes without it, as the Engine's does
        }
    auto chain = audio::dspChain(settings.eq, settings.crossfeed, settings.convolution, settings.dspOrder, impulse);
    chain.mono = settings.mono;
    const auto analysis = audio::analyzeDsp(chain, rate);
    if (!analysis.active) return {levelled ? "Dsp_FlatLevelled" : "Dsp_Flat"};
    const double attenuation = std::round(-analysis.preampDb * 10.0) / 10.0;
    return attenuation <= 0.0 ? DspSummary{"Dsp_NoHeadroom"} : DspSummary{"Dsp_Headroom", attenuation};
}

EqResponse eqResponse(const EqSettings& eq, uint32_t rate) {
    std::vector<double> frequencies(256);
    for (size_t i = 0; i < frequencies.size(); ++i)
        frequencies[i] = 20.0 * std::pow(1000.0, double(i) / double(frequencies.size() - 1));
    auto shown = eq;
    shown.enabled = true;
    auto analysis = audio::analyzeDsp(audio::eqChain(shown), rate, frequencies);
    return {std::move(analysis.leftDb), std::move(analysis.rightDb)};
}

server::SettingsDto withEqPreset(const server::SettingsDto& settings, const std::string& name, const std::vector<EqBand>& bands) {
    auto changed = settings;
    auto& presets = changed.eq.presets;
    if (const auto found = std::ranges::find(presets, name, &EqPreset::name); found != presets.end())
        found->bands = bands;
    else
        presets.push_back({name, bands});
    changed.eq.bands = bands;
    changed.eq.preset = name;
    return changed;
}

EqImport importEq(const server::SettingsDto& settings, const std::string& file) {
    const auto path = pathFromUtf8(file);
    std::ifstream in(path, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), {});
    EqImportNotes notes;
    const auto bands = parseEqualizerApo(text, &notes);
    if (bands.empty()) return {};
    auto changed = withEqPreset(settings, utf8Of(path.stem()), bands);
    changed.eq.enabled = true;
    return {changed, true, notes.held, notes.dropped};
}

std::string eqText(const EqSettings& eq, uint32_t rate) {
    auto shown = eq;
    shown.enabled = true;
    return formatEqualizerApo(eq.bands, audio::analyzeDsp(audio::eqChain(shown), rate).preampDb);
}

std::vector<audio::DecoderKind> decoders(audio::AudioFormat format) {
    return audio::decodersFor(format);
}

audio::DecoderKind decoder(const server::SettingsDto& settings, audio::AudioFormat format) {
    return decoderFor(settings.decoderByFormat, format);
}

server::SettingsDto withDecoder(const server::SettingsDto& settings, audio::AudioFormat format, audio::DecoderKind decoder) {
    auto changed = settings;
    changed.decoderByFormat[format] = decoder;
    return changed;
}

server::SettingsDto playbackReset(const server::SettingsDto& settings) {
    return server::settingsDto(resetPlayback(server::nativeSettings(settings)));
}

server::SettingsDto interfaceReset(const server::SettingsDto& settings) {
    return server::settingsDto(resetInterface(server::nativeSettings(settings)));
}

DataSizes dataSizes() {
    const auto data = dataDirectory();
    return {sizeOnDisk(data / "library.db") + sizeOnDisk(data / "library.db-wal") + sizeOnDisk(data / "library.db-shm"),
            sizeOnDisk(data / "thumbs"), sizeOnDisk(settingsPath()), sizeOnDisk(data / "logs"), sizeOnDisk(data)};
}

MoveCheck checkMove(const std::string& folder) {
    const auto to = pathFromUtf8(folder);
    std::error_code error;
    const std::filesystem::directory_iterator first(to, error), end;
    if (first != end && first->path().filename() == ".DS_Store" && std::next(first) == end)
        std::filesystem::remove(to / ".DS_Store", error);
    return {refusalToMoveData(dataDirectory(), to), camel::holdsData(to)};
}

bool leaveMove(const std::string& folder) {
    return leaveMovePending(dataDirectory(), pathFromUtf8(folder));
}

bool leaveReset() {
    std::ofstream marker(dataDirectory() / kResetPending);
    marker << 1;
    marker.close();
    return bool(marker);
}

std::string dataFolderChosen() {
    return platform::environmentPath("CAMELPLAYER_DATA").empty() ? utf8Of(chosenDataFolder()) : std::string();
}

std::string moveLeft(const std::string& data) {
    std::ifstream in(pathFromUtf8(data) / kMovePending, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

MoveDone moveData(const std::string& data, const std::string& to) {
    const auto from = pathFromUtf8(data), folder = pathFromUtf8(to);
    std::error_code error;
    std::filesystem::remove(from / kMovePending, error); // tried once: a move ended by a power cut leaves the data where it was
    constexpr char kNotKept[] = "the choice cannot be written to the preferences";
    if (camel::holdsData(folder)) {
        if (chooseDataFolder(folder)) return {{}, "data folder: using the data in " + to + ", " + data + " left as it was"};
        return {kNotKept, "data folder: not using " + to + ": " + kNotKept};
    }
    auto failure = copyData(from, folder);
    if (!failure && !chooseDataFolder(folder)) {
        removeEntries(folder);
        failure = kNotKept;
    }
    if (failure) return {*failure, "data folder: not moved to " + to + ": " + *failure};
    std::string moved = "data folder: moved from " + data + " to " + to;
    for (const auto& name : removeEntries(from)) moved += "; could not remove " + utf8Of(name);
    std::filesystem::remove(from, error);
    return {{}, moved};
}

std::string carryOutReset(const std::string& data) {
    const auto folder = pathFromUtf8(data);
    std::error_code error;
    if (!std::filesystem::exists(folder / kResetPending, error)) return {};
    std::string done = "reset: everything";
    for (const auto& name : removeEntries(folder)) done += "; could not remove " + utf8Of(name);
    return done;
}

} // namespace camel::mac
