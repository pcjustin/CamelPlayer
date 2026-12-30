// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI

struct EditedOutput: Hashable {
    let backend: camel.Backend
    let id: String

    init(_ row: Server.OutputRow) { (backend, id) = (row.backend, String(row.id)) }
}

struct Pairing: Identifiable {
    let id: String
    let label: String
    let code: Bool
    let enable: Bool
}

private extension Server.OutputRow {
    var key: String { String(Server.zoneId(backend, id)) }
    var pairable: Bool { unsupported == "password" || unsupported == "code" }
}

@MainActor
struct OutputScope {
    let model: AppModel
    let output: EditedOutput
    let settings: Server.SettingsDto

    init(_ model: AppModel, _ output: EditedOutput) {
        (self.model, self.output) = (model, output)
        settings = Bridge.outputSettings(model.settings, output.backend, std.string(output.id), model.devices)
    }

    var playback: Server.PlaybackSnapshot? { model.zone(String(Server.zoneId(output.backend, std.string(output.id))))?.playback }
    var rate: UInt32 { playback?.output.value?.sampleRate ?? 48000 }

    func change(soon: Bool = false, _ edit: (inout Server.SettingsDto) -> Void) {
        var edited = OutputScope(model, output).settings
        edit(&edited)
        let take = { (all: inout Server.SettingsDto) in
            all = Bridge.withOutputSettings(all, edited, output.backend, std.string(output.id), model.devices)
        }
        if soon { model.changeSoon(take) } else { model.change(take) }
    }

    func bind<Value>(_ path: WritableKeyPath<Server.SettingsDto, Value>) -> Binding<Value> {
        Binding { settings[keyPath: path] } set: { value in change { $0[keyPath: path] = value } }
    }
}

extension SettingsPages {
    var outputs: SettingsPage {
        let zones = zones
        let kinds: [camel.Backend] = [.CoreAudio, .Wasapi, .Asio, .Ks, .Network, .HQPlayer]
        let refreshing = state.refresh.map { model.shown.run == $0.run && model.shown.command.id < $0.id } ?? false
        var groups = kinds.compactMap { kind -> SettingsGroup? in
            let rows = zones.outputs.filter { $0.backend == kind || kind == .Network && $0.backend == .AirPlay }
            guard !rows.isEmpty || kind == .HQPlayer else { return nil }
            let add = kind != .HQPlayer ? nil : AnyView(Button(words("Output_AddHQPlayer")) { state.adding = true }.buttonStyle(FilledButtonStyle()))
            return SettingsGroup(title: kind == .Network ? words("Output_NetworkGroup") : String(Bridge.backendText(kind)),
                                 rows: rows.map { line($0, zones) }, below: add)
        }
        groups += [SettingsGroup(rows: [
            SettingsRow(words("Settings_Refresh.Content"), note: words("Settings_RefreshNote"), enabled: !refreshing).with {
                if refreshing { ProgressView().controlSize(.small) }
                Button(words("Settings_Refresh.Content")) {
                    var command = Server.Command()
                    command.kind = .RefreshDevices
                    let run = model.shown.run
                    model.submit(command) { state.refresh = $0.map { ($0.id, run) } }
                }
                .buttonStyle(FilledButtonStyle())
            },
        ]), resetOutputs()]
        return SettingsPage(title: words("Settings_Outputs.Text"), subtitle: words("Settings_OutputsNote.Text"), owner: .controlled, groups: groups)
    }

    private func line(_ row: Server.OutputRow, _ zones: Zones) -> SettingsRow {
        let label = row.backend == .AirPlay ? zones.menuLabel(row) : zones.label(row), output = EditedOutput(row), kept = Handed(value: row)
        let dsp = words.dsp(OutputScope(model, output).settings) == words("Output_DspNone") ? "" : words("Output_Dsp")
        let note = [status(row), dsp].filter { !$0.isEmpty }.joined(separator: " · ")
        return SettingsRow(label, id: row.key, note: note, words: "\(words("Output_Rename")) \(words("Output_Delete"))") {
            state.open(.output(output))
        }
        .with {
            Toggle(words("Output_ButtonOn", words("Output_Enabled"), label), isOn: Binding { kept.value.enabled } set: { on in
                if on, kept.value.pairable { pair(kept.value, label, enable: true) } else { Task { await model.turn(kept.value, label, on: on) } }
            })
            .toggleStyle(.switch).labelsHidden().help(words("Output_Enabled"))
            .disabled(row.selected || !row.unsupported.empty() && !row.pairable)
            More(words: words, name: label) { menu(kept.value, label) }
        }
    }

    private func status(_ row: Server.OutputRow) -> String {
        let reason = !row.connected ? words("Device_NotConnected") : row.unsupported.empty() ? "" : words(Self.reason(String(row.unsupported)))
        return !row.selected ? reason : reason.isEmpty ? words("Output_InUse") : words("Output_InUseUnsupported", reason)
    }

    private static func reason(_ told: String) -> String {
        switch told {
        case "encrypted": "Output_AirPlayEncrypted"
        case "password": "Output_AirPlayPassword"
        case "code": "Output_AirPlayCode"
        case "format": "Output_AirPlayFormat"
        case "home": "Output_AirPlayHomeOnly"
        default: "Output_AirPlayRefused"
        }
    }

    private func menu(_ row: Server.OutputRow, _ label: String) -> [MenuEntry] {
        var entries = [MenuEntry(title: words("Output_Rename") + "…", icon: .rename) { Task { await model.askRename(row, label) } }]
        if row.pairable { entries.append(MenuEntry(title: words("Output_Pair")) { pair(row, label, enable: !row.selected) }) }
        if row.saved {
            entries.append(MenuEntry(title: words("Output_Delete") + "…", icon: .delete) { Task { await model.askDelete(row, label) } })
        }
        return entries
    }

    private func pair(_ row: Server.OutputRow, _ label: String, enable: Bool) {
        state.pairing = Pairing(id: String(row.id), label: label, code: row.unsupported == "code", enable: enable)
    }

    func output(_ output: EditedOutput) -> SettingsPage? {
        let zones = zones
        guard let row = zones.outputs.first(where: { EditedOutput($0) == output }) else { return nil }
        return OutputPage(pages: self, scope: OutputScope(model, output), row: row, zones: zones).page
    }
}

extension AppModel {
    var outputsShown: Server.Snapshot {
        var snapshot = shown
        snapshot.settings = settings
        return snapshot
    }

    private var rows: [Server.OutputRow] { Zones(outputsShown, words).outputs }

    func turn(_ row: Server.OutputRow, _ label: String, on: Bool) async {
        if !on, zone(row.key)?.playback.state == .Playing,
           await !Dialog.ask(words("Output_TurnOffTitle", label), words("Output_TurnOffText"), primary: words("Output_TurnOff"),
                             cancel: words("Reset_Cancel"), safe: true) { return }
        var enabled = row
        enabled.enabled = true
        if on, Server.nameTaken(Bridge.outputRows(settings, devices), enabled) { return await askOwnName(enabled, enable: true) }
        change { $0 = Bridge.withOutputEnabled($0, row, on, devices) }
    }

    func askSameNames() async {
        let on = rows.filter(\.enabled)
        for (index, row) in on.enumerated() where on[..<index].contains(where: { Server.showOneName($0, row) }) {
            return await askOwnName(row, enable: false)
        }
    }

    private func askOwnName(_ row: Server.OutputRow, enable: Bool) async {
        let all = Bridge.outputRows(settings, devices), others = Handed(value: (all, row))
        let name = await Dialog.text(
            words("Output_SameNameTitle", Zones(outputsShown, words).menuLabel(row)), words("Output_SameNameText"), label: words("Output_SameNameBox"),
            value: String(Server.freeName(all, row)), primary: words(enable ? "Output_SameNameEnable" : "Output_Rename"), cancel: words("Reset_Cancel"),
            refused: words("Output_SameNameTaken")
        ) { typed in
            var named = others.value.1
            named.name = std.string(typed.trimmed)
            return !typed.trimmed.isEmpty && !Server.nameTaken(others.value.0, named)
        }
        guard let name else { return }
        change {
            $0 = Bridge.withOutputName($0, row, std.string(name.trimmed), devices)
            if enable { $0 = Bridge.withOutputEnabled($0, row, true, devices) }
        }
    }

    func askRename(_ row: Server.OutputRow, _ label: String) async {
        guard let name = await Dialog.text(words("Output_RenameTitle", label), label: words("Output_RenameNote"), value: String(row.alias),
                                           primary: words("Output_Rename"), cancel: words("Reset_Cancel")) else { return }
        change { $0 = Bridge.withOutputName($0, row, std.string(name.trimmed), devices) }
        await askSameNames()
    }

    func deleteText(_ zone: Server.ZoneSnapshot?) -> String {
        let text = words(zone?.queue.entries.empty() == false ? "Output_DeleteQueueText" : "Output_DeleteText")
        return zone?.playback.state == .Playing ? words("Output_DeletePlaying") + "\n" + text : text
    }

    func askDelete(_ row: Server.OutputRow, _ label: String) async {
        let id = row.key, queued = zone(id).map { !$0.queue.entries.empty() } ?? false
        let keep = NSButton(checkboxWithTitle: words("Output_DeleteKeepQueue"), target: nil, action: nil)
        keep.sizeToFit()
        guard await Dialog.ask(words("Output_DeleteTitle", label), deleteText(zone(id)),
                               primary: words("Output_Delete"), cancel: words("Reset_Cancel"), safe: true, accessory: queued ? keep : nil)
        else { return }
        if queued, keep.state == .on, await !saveQueue(named: words("Output_DeletedQueueName", label), zone: id) { return }
        var command = Server.Command()
        (command.kind, command.zone) = (.DeleteOutput, std.string(id))
        submit(command)
    }

    func addHQPlayer(_ address: std.string) {
        change { $0 = Bridge.withHQPlayer($0, address, devices) }
        submit(.RefreshDevices)
    }

    func pair(_ receiver: String, _ label: String, with code: String) async -> String? {
        var command = Server.Command()
        (command.kind, command.receiver, command.code) = (.PairAirPlay, std.string(receiver), std.string(code))
        let run = shown.run
        guard let stamp = await submitted(command) else { return words("AirPlay_PairFailed", label, words("Reason_lost")) }
        while shown.run == run, shown.finished.command < stamp.id {
            do { try await Task.sleep(for: .milliseconds(100)) } catch { return "" }
        }
        if shown.run != run { return words("AirPlay_PairFailed", label, words("Reason_lost")) }
        guard shown.finished.command == stamp.id, let failure = shown.finished.failure.value else { return nil }
        Bridge.logLine(std.string("AirPlay pairing: \(failure.detail)"))
        return words.unpaired(label, failure)
    }
}

struct Sheet<Content: View, Buttons: View>: View {
    let title: String
    var width: CGFloat = 460
    @ViewBuilder let content: Content
    @ViewBuilder let buttons: Buttons
    @Environment(\.look) private var look

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(title).font(TextStyle.subtitle.font).accessibilityAddTraits(.isHeader)
            content
            HStack(spacing: 8) { buttons }.frame(maxWidth: .infinity, alignment: .trailing).padding(.top, 8)
        }
        .padding(24)
        .frame(width: width)
        .font(TextStyle.body.font)
        .foregroundStyle(look.color(.textFillColorPrimary))
        .tint(look.color(.accentFillColorDefault))
        .background(look.color(.solidBackgroundFillColorBase))
    }
}

struct PairingSheet: View {
    let model: AppModel
    let pairing: Pairing
    @State private var secret = ""
    @State private var problem = ""
    @State private var asking: Task<Void, Never>?
    @Environment(\.dismiss) private var dismiss
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words
        Sheet(title: words("AirPlay_PairTitle", pairing.label)) {
            Text(words(pairing.code ? "AirPlay_PairCode" : "AirPlay_PairPassword", pairing.label)).fixedSize(horizontal: false, vertical: true)
            SecureField(words(pairing.code ? "AirPlay_PairCodeName" : "AirPlay_PairPasswordName"), text: $secret).textFieldStyle(.roundedBorder)
            if !problem.isEmpty {
                Text(problem).foregroundStyle(look.color(.systemFillColorCritical)).fixedSize(horizontal: false, vertical: true)
            }
            if asking != nil { ProgressView().progressViewStyle(.linear).accessibilityLabel(words("AirPlay_PairWaiting", pairing.label)) }
            Text(words("AirPlay_PairKept")).font(TextStyle.caption.font).fixedSize(horizontal: false, vertical: true)
        } buttons: {
            Button(words("AirPlay_PairButton"), action: send).buttonStyle(FilledButtonStyle(accent: true)).keyboardShortcut(.defaultAction)
                .disabled(secret.isEmpty || asking != nil)
            Button(words("Reset_Cancel")) { dismiss() }.buttonStyle(FilledButtonStyle()).keyboardShortcut(.cancelAction)
        }
        .onAppear {
            guard pairing.code else { return }
            var command = Server.Command()
            (command.kind, command.receiver) = (.ShowAirPlayCode, std.string(pairing.id))
            model.submit(command)
        }
        .onDisappear { asking?.cancel() }
    }

    private func send() {
        problem = ""
        asking = Task {
            let told = await model.pair(pairing.id, pairing.label, with: secret)
            guard !Task.isCancelled else { return }
            asking = nil
            if let told {
                problem = told
                announce(told)
                return
            }
            dismiss()
            if pairing.enable { await model.turnOnPaired(pairing.id, pairing.label) }
        }
    }
}

extension AppModel {
    fileprivate func turnOnPaired(_ receiver: String, _ label: String) async {
        if let row = rows.first(where: { $0.backend == .AirPlay && $0.id == std.string(receiver) }) { await turn(row, label, on: true) }
    }
}

struct HQPlayerSheet: View {
    let model: AppModel
    @State private var host = ""
    @State private var port = "4321"
    @Environment(\.dismiss) private var dismiss
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words, portOk = Bridge.isPort(std.string(port.trimmed))
        Sheet(title: words("Output_AddHQPlayer")) {
            Labelled(name: words("Output_HQPlayerHost")) {
                TextField(words("Output_HQPlayerHost"), text: $host, prompt: Text(verbatim: "localhost")).textFieldStyle(.roundedBorder)
                    .accessibilityLabel(words("Output_HQPlayerHost"))
            }
            if portOk, address.empty() { wrong("Output_HQPlayerBadHost") }
            Labelled(name: words("Output_HQPlayerPort")) {
                TextField(words("Output_HQPlayerPort"), text: $port).textFieldStyle(.roundedBorder).frame(width: 110)
                    .accessibilityLabel(words("Output_HQPlayerPort"))
            }
            if !portOk { wrong("Output_HQPlayerBadPort") }
            Text(words("Output_HQPlayerNote")).font(TextStyle.caption.font).fixedSize(horizontal: false, vertical: true)
        } buttons: {
            Button(words("Output_HQPlayerAdd")) {
                model.addHQPlayer(address)
                dismiss()
            }
            .buttonStyle(FilledButtonStyle(accent: true)).keyboardShortcut(.defaultAction).disabled(address.empty())
            Button(words("Reset_Cancel")) { dismiss() }.buttonStyle(FilledButtonStyle()).keyboardShortcut(.cancelAction)
        }
    }

    private var address: std.string { Bridge.hqplayerAddress(std.string(host.trimmed), std.string(port.trimmed)) }

    private func wrong(_ key: String) -> some View { Text(model.words(key)).foregroundStyle(look.color(.systemFillColorCritical)) }
}

protocol RateSettings {
    var fixedRate: UInt32 { get set }
    var upsampling: camel.Upsampling { get set }
    var upsamplingMultiple: UInt32 { get set }
    var filter: camel.ResampleFilter { get set }
    var dsdUpsampling: camel.DsdUpsamplingSettings { get set }
    var dspOnDsd: Bool { get set }
    var maxSampleRate: UInt32 { get set }
    var maxDsdRate: UInt32 { get set }
    var dsdOutput: camel.DsdOutput { get set }
    var dsdPcmRate: UInt32 { get set }
}
extension camel.CoreAudioSettings: RateSettings {}
extension camel.WasapiSettings: RateSettings {}
extension camel.AsioSettings: RateSettings {}
extension camel.KsSettings: RateSettings {}
extension camel.NetworkSettings: RateSettings {}

struct RateRules {
    let rate, multiple, filter, shape, dsdUpsampling, upsamples, dsdMultiple, pcmDsdRate, pcmDsdRateFree, dspOnDsd, dspOnDsdShown, dsdPcmRate: Bool

    init(_ settings: some RateSettings, enabled: Bool, mono: Bool) {
        let dsd = enabled && settings.dsdOutput != .Pcm, mode = settings.dsdUpsampling.mode
        upsamples = dsd && mode != .Off
        rate = enabled && !(upsamples && settings.dsdUpsampling.pcm)
        multiple = rate && settings.fixedRate == 0 && settings.upsampling == .IntegerMultiple
        filter = enabled
        shape = enabled && settings.filter.quality != .Quick
        dsdUpsampling = dsd
        dsdMultiple = upsamples && mode == .Multiple
        pcmDsdRate = upsamples && settings.dsdUpsampling.pcm
        pcmDsdRateFree = pcmDsdRate && mode == .Multiple
        dspOnDsd = dsd && !upsamples && !mono
        dspOnDsdShown = settings.dspOnDsd || mode != .Off || mono
        dsdPcmRate = !enabled || settings.fixedRate == 0 && settings.upsampling == .Off
    }
}

private func kilohertz(_ rate: UInt32) -> String { String(format: "%.1f kHz", Double(rate) / 1000) }

@MainActor
private struct OutputPage {
    let pages: SettingsPages
    let scope: OutputScope
    let row: Server.OutputRow
    let zones: Zones
    private var model: AppModel { pages.model }
    private var words: Words { pages.words }
    private var settings: Server.SettingsDto { scope.settings }
    private var output: EditedOutput { scope.output }

    var page: SettingsPage {
        var groups: [SettingsGroup] = []
        if row.selected { groups.append(status) }
        groups += [volume, dsp]
        switch output.backend {
        case .Network: groups += network
        case .HQPlayer: groups += hqplayer
        case .AirPlay: groups += airplay
        case .Wasapi: groups += wasapi
        case .Asio: groups += asio
        case .Ks: groups += ks
        default: groups += coreaudio
        }
        let label = zones.label(row), kind = output.backend == .Network ? words("Output_NetworkGroup") : String(Bridge.backendText(output.backend))
        groups.append(pages.reset(words("Reset_Output"), words("Reset_OutputNote"), question: words("Reset_PageQuestion", label), words("Reset_OutputText")) {
            model.change { $0 = Bridge.outputReset($0, output.backend, std.string(output.id), model.devices) }
        })
        return SettingsPage(title: label, subtitle: "\(kind) · \(words("Settings_ApplyNote.Text"))", owner: .controlled, up: .outputs, groups: groups)
    }

    private var status: SettingsGroup {
        let playback = model.shown.playback
        var rows = [SettingsRow(words("Status_Idle"))]
        if let output = playback.output.value {
            let ms = output.sampleRate > 0 ? 1000 * Double(playback.bufferFrames) / Double(output.sampleRate) : 0
            rows = [
                SettingsRow(words("Status_Output.Text")).text(String(camel.audio.describe(output))),
                SettingsRow(words("Status_Mode.Text")).text(SignalPath.mode(String(playback.outputMode), words)),
                SettingsRow(words("Status_Buffer.Text")).text(words("Status_BufferValue", "\(playback.bufferFrames)", String(format: "%.1f", ms))),
                SettingsRow(words("Status_Underruns.Text")).text("\(playback.underruns)"),
                SettingsRow(words("Status_Details.Text"))
                    .text(String(playback.outputDetail).replacing("; ", with: "\n").replacing(", ", with: "\n")),
            ]
        }
        let lost = playback.error.value == .DeviceNotFound, adjusted = Array(playback.outputAdjustments)
        return SettingsGroup(title: words("Settings_Status.Text"), rows: rows, content: !lost && adjusted.isEmpty ? nil : AnyView(VStack(spacing: 0) {
            if lost { InfoBar(title: words("Status_NotConnected"), message: "", closeName: "", kind: .failed, closable: false) {} }
            ForEach(Array(adjusted.enumerated()), id: \.offset) { _, adjustment in
                InfoBar(title: words("Status_Adjusted"), message: words.adjusted(adjustment), closeName: "", closable: false) {}
            }
        }))
    }

    private var volume: SettingsGroup {
        let backend = output.backend
        let note = backend == .AirPlay ? "Volume_NoteAirPlay" : backend == .HQPlayer ? "Volume_NoteHQPlayer"
            : backend == .Network ? "Volume_NotePlayer" : "Volume_NoteLocal"
        return SettingsGroup(title: words("Settings_VolumeAndChanges"), rows: [
            SettingsRow(words("Settings_VolumeMode.Header"), note: words(note), folds: true).pick(scope.bind(\.volume.mode), modes),
            SettingsRow(words("Settings_Autoplay.Header"))
                .pick(scope.bind(\.autoplay), [(true, words("Settings_Autoplay.OnContent")), (false, words("Settings_Autoplay.OffContent"))]),
            SettingsRow(words("Settings_AutoplayPick.Header"), enabled: settings.autoplay)
                .pick(scope.bind(\.autoplaySimilar), [(true, words("Settings_AutoplayPick.SimilarContent")), (false, words("Settings_AutoplayPick.RandomContent"))]),
            SettingsRow(words("Settings_Crossfade.Text"), note: words("Settings_CrossfadeNote.Text"), folds: true)
                .toggle(scope.bind(\.crossfade.enabled)),
            SettingsRow(words("Settings_CrossfadeSeconds.Header"), enabled: settings.crossfade.enabled)
                .number(scope.bind(\.crossfade.seconds), 1...10, step: 0.5),
        ])
    }

    private var modes: [(camel.VolumeMode, String)] {
        let fixed = (camel.VolumeMode.Fixed, words("Settings_VolumeFixed.Content")), software = (camel.VolumeMode.Software, words("Volume_ModeSoftware"))
        switch output.backend {
        case .Network, .AirPlay: return [fixed, (.Player, words("Volume_ModePlayer"))]
        case .HQPlayer: return [fixed, software, (.Player, words("Volume_ModeHQPlayerItem.Content"))]
        default:
            let own = scope.playback?.playerVolume.value != nil || settings.volume.mode == .Player
            return [fixed, software] + (own ? [(.Player, words("Volume_ModeDevice"))] : [])
        }
    }

    private var dsp: SettingsGroup {
        let others = zones.outputs.filter { ($0.enabled || $0.selected) && EditedOutput($0) != output }
        return SettingsGroup(title: words("Output_Dsp"), rows: [
            SettingsRow(words("Output_DspSetUp"), note: words.dsp(settings)) {
                pages.state.dspOutput = output
                pages.state.open(.dsp)
            },
            SettingsRow(words("Output_CopyDspFrom"), enabled: !others.isEmpty).with {
                MenuButton(style: FilledButtonStyle(), entries: {
                    others.map { other in
                        MenuEntry(title: zones.menuLabel(other)) {
                            let from = Bridge.outputSettings(model.settings, other.backend, other.id, model.devices)
                            scope.change { $0 = Bridge.withDspOf($0, from) }
                        }
                    }
                }) { Text(words("Output_CopyDspChoose")) }
                    .accessibilityLabel("\(words("Output_CopyDspFrom")), \(words("Output_CopyDspChoose"))")
            },
            SettingsRow(words("Output_DspAllOff")).button(words("Output_DspAllOff")) { scope.change { $0 = Bridge.withDspOff($0) } },
        ])
    }

    private var coreaudio: [SettingsGroup] {
        let enabled = !settings.coreaudio.shared
        return [
            format([
                SettingsRow(words("Settings_WasapiShare.Header"))
                    .pick(scope.bind(\.coreaudio.shared), [(false, words("Share_Exclusive")), (true, words("Share_Shared"))]),
                SettingsRow(words("Settings_WasapiSharedQuality.Header"), enabled: !enabled)
                    .pick(scope.bind(\.coreaudio.sharedResampleQuality), words.qualities),
            ] + rates(\.coreaudio, enabled: enabled) + [maxPcm(\.coreaudio.maxSampleRate, follow: "Limit_FollowDevice", enabled: enabled)]),
            dsd(\.coreaudio, [(.Dop, words("Dsd_Dop")), (.Pcm, words("Dsd_Pcm"))], follow: "Limit_FollowDevice", enabled: enabled),
            advanced(\.coreaudio, \.coreaudio.timing, enabled: enabled),
        ]
    }

    private var wasapi: [SettingsGroup] {
        let own = settings.wasapi, enabled = !own.shared
        return [
            format([
                SettingsRow(words("Settings_WasapiShare.Header"))
                    .pick(scope.bind(\.wasapi.shared), [(false, words("Share_Exclusive")), (true, words("Mac_ShareWindows"))]),
                SettingsRow(words("Settings_WasapiSharedQuality.Header"), enabled: !enabled)
                    .pick(scope.bind(\.wasapi.sharedResampleQuality), words.qualities),
                SettingsRow(words("Settings_WasapiMode.Header"))
                    .pick(scope.bind(\.wasapi.eventDriven), [(true, words("Mode_Event")), (false, words("Mode_Polling"))]),
                sampleFormat(\.wasapi.sampleType),
            ] + rates(\.wasapi, enabled: enabled) + [maxPcm(\.wasapi.maxSampleRate, follow: "Limit_FollowDevice", enabled: enabled)]),
            dsd(\.wasapi, [(.Dop, words("Dsd_Dop")), (.Pcm, words("Dsd_Pcm"))], follow: "Limit_FollowDevice", enabled: enabled),
            advanced(\.wasapi, \.wasapi.timing, enabled: enabled, [
                SettingsRow(words("Settings_Period.Header"))
                    .pick(scope.bind(\.wasapi.period), [(camel.WasapiPeriod.Default, words("Period_Default")), (.Minimum, words("Period_Minimum")),
                                                        (.Custom, words("Period_Custom"))]),
                SettingsRow(words("Settings_PeriodMs.Header"), enabled: own.period == .Custom).number(scope.bind(\.wasapi.customPeriodMs), 1...500),
                SettingsRow(words("Settings_PollBuffer.Header"), enabled: !own.eventDriven).number(scope.bind(\.wasapi.pollBufferMs), 20...2000),
            ] + priority(\.wasapi.mmcssTask, \.wasapi.mmcssPriority)),
        ]
    }

    private var asio: [SettingsGroup] {
        [
            format([
                SettingsRow(words("Settings_AsioPanel.Content"), enabled: row.selected)
                    .button(words("Settings_AsioPanel.Content")) { model.submit(.ShowControlPanel) },
                SettingsRow(words("Settings_AsioLeft.Header")).number(channel(\.asio.outLeft), 1...64),
                SettingsRow(words("Settings_AsioRight.Header")).number(channel(\.asio.outRight), 1...64),
            ] + rates(\.asio, enabled: true) + [maxPcm(\.asio.maxSampleRate, follow: "Limit_FollowDevice")]),
            dsd(\.asio, [(.Native, words("Dsd_Native")), (.Dop, words("Dsd_Dop")), (.Pcm, words("Dsd_Pcm"))], follow: "Limit_FollowDevice"),
            advanced(\.asio, \.asio.timing, [
                SettingsRow(words("Settings_AsioBuffer.Header")).number(Binding { Double(settings.asio.bufferSize) } set: { size in
                    scope.change { $0.asio.bufferSize = Int(size) }
                }, 0...65536),
            ]),
        ]
    }

    private var ks: [SettingsGroup] {
        [
            format([
                SettingsRow(words("Settings_KsMode.Header"), note: words("Settings_KsNote.Text"))
                    .pick(scope.bind(\.ks.mode), [(camel.KsMode.Auto, words("KsMode_Auto")), (.WaveRtEvent, words("KsMode_RtEvent")),
                                                  (.WaveRtPoll, words("KsMode_RtPoll")), (.Standard, words("KsMode_Standard"))]),
                sampleFormat(\.ks.sampleType),
            ] + rates(\.ks, enabled: true) + [maxPcm(\.ks.maxSampleRate, follow: "Limit_FollowDevice")]),
            dsd(\.ks, [(.Dop, words("Dsd_Dop")), (.Pcm, words("Dsd_Pcm"))], follow: "Limit_FollowDevice"),
            advanced(\.ks, \.ks.timing, [
                SettingsRow(words("Settings_KsBuffer.Header")).number(scope.bind(\.ks.bufferMs), 2...1000),
                SettingsRow(words("Settings_KsPacketCount.Header")).number(Binding { Double(settings.ks.packetCount) } set: { count in
                    scope.change { $0.ks.packetCount = Int32(count) }
                }, 2...16),
                SettingsRow(words("Settings_KsPacketMs.Header")).number(scope.bind(\.ks.packetMs), 1...200),
            ] + priority(\.ks.mmcssTask, \.ks.mmcssPriority)),
        ]
    }

    private var network: [SettingsGroup] {
        [
            format(rates(\.network, enabled: true) + [
                maxPcm(\.network.maxSampleRate, follow: "Limit_FollowPlayer"),
                SettingsRow(words("Settings_NetworkBits.Header"))
                    .pick(scope.bind(\.network.maxBits), [(UInt32(0), words("Limit_FollowPlayer")), (16, "16-bit")]),
                SettingsRow(words("Settings_NetworkGapless.Header"), note: words("Settings_NetworkGaplessNote.Text"), folds: true,
                            words: words("Settings_NetworkGapless.OnContent"))
                    .toggle(scope.bind(\.network.gapless)),
            ]),
            dsd(\.network, [(.Native, words("Dsd_Dsf")), (.Dop, words("Dsd_Dop")), (.Pcm, words("Dsd_Pcm"))], follow: "Limit_FollowPlayer"),
            advanced(\.network, \.network.timing),
        ]
    }

    private var hqplayer: [SettingsGroup] {
        [format([dsdOutput(\.hqplayer.dsdOutput, [(.Native, words("Dsd_DsfHQPlayer")), (.Pcm, words("Dsd_Pcm"))]),
                 SettingsRow(words("Settings_DsdPcmRate.Header"))
                     .pick(scope.bind(\.hqplayer.dsdPcmRate), Bridge.dsdPcmRates().map { ($0, kilohertz($0)) })])]
    }

    private var airplay: [SettingsGroup] {
        let channels = SettingsRow(words("Settings_AirPlayChannels.Header"), note: words("Settings_AirPlayChannelsNote.Text"), folds: true)
            .pick(scope.bind(\.airplay.channels), [(camel.AirPlayChannels.Stereo, words("Channels_Stereo")), (.Left, words("Channels_Left")),
                                                   (.Right, words("Channels_Right"))])
        return [SettingsGroup(title: words("Output_ChannelsAndConversion"), rows: (row.pair ? [] : [channels]) + [
            SettingsRow(words("Output_AirPlayQuality"), note: words("Output_AirPlayQualityNote"))
                .pick(model.setting(\.resampleQuality) { $0.resampleQuality = $1 }, words.qualities),
        ])]
    }

    private func format(_ rows: [SettingsRow]) -> SettingsGroup { SettingsGroup(title: words("Output_Format"), rows: rows) }

    private func channel(_ path: WritableKeyPath<Server.SettingsDto, Int32>) -> Binding<Double> {
        Binding { Double(settings[keyPath: path]) + 1 } set: { value in scope.change { $0[keyPath: path] = Int32(value) - 1 } }
    }

    private func sampleFormat(_ path: WritableKeyPath<Server.SettingsDto, Bridge.SampleChoice>) -> SettingsRow {
        let kept = scope.bind(path)
        return SettingsRow(words("Settings_SampleFormat.Header")).pick(Binding { kept.wrappedValue.value } set: { type in
            kept.wrappedValue = type.map { Bridge.SampleChoice($0) } ?? Bridge.SampleChoice()
        }, [(camel.audio.SampleType?.none, words("Format_Auto")), (.Int16, "16"), (.Int24, "24"), (.Int24In32, "24-in-32"), (.Int32, "32")])
    }

    private func priority(_ task: WritableKeyPath<Server.SettingsDto, camel.MmcssTask>,
                          _ priority: WritableKeyPath<Server.SettingsDto, camel.MmcssPriority>) -> [SettingsRow] {
        [
            SettingsRow(words("Settings_MmcssTask.Header"))
                .pick(scope.bind(task), [(camel.MmcssTask.ProAudio, "Pro Audio"), (.Playback, "Playback"), (.Disabled, words("Mmcss_Disabled"))]),
            SettingsRow(words("Settings_MmcssPriority.Header"))
                .pick(scope.bind(priority), [(camel.MmcssPriority.Normal, words("Priority_Normal")), (.High, words("Priority_High")),
                                             (.Critical, words("Priority_Critical"))]),
        ]
    }

    private func rates<S: RateSettings>(_ path: WritableKeyPath<Server.SettingsDto, S>, enabled: Bool) -> [SettingsRow] {
        let own = settings[keyPath: path], rules = RateRules(own, enabled: enabled, mono: model.settings.mono)
        let rate = SettingsRow(words("Settings_FixedRate.Header"), note: words("Settings_FixedRate.Description"), enabled: rules.rate).pick(Binding {
            own.fixedRate > 0 ? Int(own.fixedRate) : -Int(own.upsampling.rawValue)
        } set: { chosen in
            scope.change {
                $0[keyPath: path].fixedRate = UInt32(max(chosen, 0))
                $0[keyPath: path].upsampling = camel.Upsampling(rawValue: .init(max(-chosen, 0))) ?? .Off
            }
        }, [(0, words("Rate_FollowFile")), (-Int(camel.Upsampling.IntegerHighest.rawValue), words("Rate_IntegerHighest")),
            (-Int(camel.Upsampling.IntegerMultiple.rawValue), words("Rate_IntegerMultiple")),
            (-Int(camel.Upsampling.AnyHighest.rawValue), words("Rate_AnyHighest"))]
            + Bridge.fixedRates().map { (Int($0), words("Rate_Always", kilohertz($0))) })
        return [rate] + (rules.multiple ? [
            SettingsRow(words("Settings_UpsamplingMultiple.Header"))
                .pick(scope.bind(path.appending(path: \.upsamplingMultiple)), Bridge.upsamplingMultiples().map { ($0, "\($0)×") }),
        ] : [])
    }

    private func maxPcm(_ path: WritableKeyPath<Server.SettingsDto, UInt32>, follow: String, enabled: Bool = true) -> SettingsRow {
        SettingsRow(words("Settings_MaxPcmRate.Header"), note: words("Settings_MaxPcmRate.Description"), enabled: enabled)
            .pick(scope.bind(path), [(UInt32(0), words(follow))] + Bridge.fixedRates().map { ($0, kilohertz($0)) })
    }

    private func dsdOutput(_ path: WritableKeyPath<Server.SettingsDto, camel.DsdOutput>, _ choices: [(camel.DsdOutput, String)]) -> SettingsRow {
        let kept = scope.bind(path)
        return SettingsRow(words("Settings_DsdOutput.Header")).pick(Binding {
            choices.contains { $0.0 == kept.wrappedValue } ? kept.wrappedValue : choices[0].0
        } set: { kept.wrappedValue = $0 }, choices)
    }

    private func dsd<S: RateSettings>(_ path: WritableKeyPath<Server.SettingsDto, S>, _ outputs: [(camel.DsdOutput, String)], follow: String,
                                      enabled: Bool = true) -> SettingsGroup {
        let own = settings[keyPath: path], upsampling = own.dsdUpsampling
        let rules = RateRules(own, enabled: enabled, mono: model.settings.mono), dspOnDsd = scope.bind(path.appending(path: \.dspOnDsd))
        var rows = [
            dsdOutput(path.appending(path: \.dsdOutput), outputs),
            SettingsRow(words("Settings_DsdPcmRate.Header"), enabled: rules.dsdPcmRate)
                .pick(scope.bind(path.appending(path: \.dsdPcmRate)), Bridge.dsdPcmRates().map { ($0, kilohertz($0)) }),
            SettingsRow(words("Settings_MaxDsdRate.Header"), note: words("Settings_MaxDsdRate.Description"), enabled: enabled)
                .pick(scope.bind(path.appending(path: \.maxDsdRate)), [(UInt32(0), words(follow))] + Bridge.maxDsdRates().map { ($0, "DSD\($0)") }),
            SettingsRow(words("Settings_DsdUpsampling.Header"), enabled: rules.dsdUpsampling).pick(Binding {
                upsampling.mode == .Set ? Int(upsampling.rate) : -Int(upsampling.mode.rawValue)
            } set: { chosen in
                scope.change {
                    $0[keyPath: path].dsdUpsampling.mode = chosen > 0 ? .Set : camel.DsdUpsampling(rawValue: .init(-chosen)) ?? .Off
                    if chosen > 0 { $0[keyPath: path].dsdUpsampling.rate = UInt32(chosen) }
                }
            }, [(0, words("DsdUpsampling_Off")), (-Int(camel.DsdUpsampling.Highest.rawValue), words("DsdUpsampling_Highest")),
                (-Int(camel.DsdUpsampling.Multiple.rawValue), words("DsdUpsampling_Multiple"))]
                + Bridge.dsdSetRates().map { (Int($0), words("Rate_Always", "DSD\($0)")) }),
        ]
        if rules.dsdMultiple {
            rows.append(SettingsRow(words("Settings_DsdUpsamplingMultiple.Header"))
                .pick(scope.bind(path.appending(path: \.dsdUpsampling.multiple)), Bridge.dsdMultiples().map { ($0, "\($0)×") }))
        }
        if rules.upsamples {
            rows += [SettingsRow(words("Settings_PcmAsDsd.OnContent")).toggle(scope.bind(path.appending(path: \.dsdUpsampling.pcm))),
                     SettingsRow(words("Settings_Modulator.Header")).pick(scope.bind(path.appending(path: \.filter.modulatorOrder)),
                                                                         Bridge.modulatorOrders().map { ($0, words("Modulator_Order\($0)")) })]
        }
        if rules.pcmDsdRate {
            rows.append(SettingsRow(words("Settings_PcmDsdRate.Header"), enabled: rules.pcmDsdRateFree)
                .pick(scope.bind(path.appending(path: \.dsdUpsampling.rate)), Bridge.dsdSetRates().map { ($0, "DSD\($0)") }))
        }
        rows.append(SettingsRow(words("Settings_DspOnDsd.OnContent"), enabled: rules.dspOnDsd)
            .toggle(Binding { rules.dspOnDsdShown } set: { dspOnDsd.wrappedValue = $0 }))
        return SettingsGroup(title: "DSD", rows: rows)
    }

    private func advanced<S: RateSettings>(_ path: WritableKeyPath<Server.SettingsDto, S>, _ timing: WritableKeyPath<Server.SettingsDto, camel.PlaybackTiming>,
                                           enabled: Bool = true, _ own: [SettingsRow] = []) -> SettingsGroup {
        let rules = RateRules(settings[keyPath: path], enabled: enabled, mono: model.settings.mono)
        func number(_ part: WritableKeyPath<camel.PlaybackTiming, UInt32>) -> Binding<Double> {
            let kept = scope.bind(timing.appending(path: part))
            return Binding { Double(kept.wrappedValue) } set: { kept.wrappedValue = UInt32($0) }
        }
        var rows = [
            SettingsRow(words("Settings_FilterQuality.Header"), enabled: rules.filter)
                .pick(scope.bind(path.appending(path: \.filter.quality)), words.qualities),
            SettingsRow(words("Settings_FilterPhase.Header"), enabled: rules.shape)
                .pick(scope.bind(path.appending(path: \.filter.phase)), [(camel.FilterPhase.Linear, words("Phase_Linear")),
                                                                         (.Intermediate, words("Phase_Intermediate")), (.Minimum, words("Phase_Minimum"))]),
            SettingsRow(words("Settings_FilterPassband.Header"), enabled: rules.shape)
                .pick(scope.bind(path.appending(path: \.filter.passband)), [(camel.FilterPassband.Standard, words("Passband_Standard")),
                                                                            (.Steep, words("Passband_Steep")), (.Gentle, words("Passband_Gentle"))]),
        ] + own + [
            SettingsRow(words("Settings_Predecode.Header"), note: words("Settings_Predecode.Description")).number(number(\.predecodeSeconds), 1...60),
            SettingsRow(words("Settings_FormatSilence.Header")).number(number(\.formatChangeSilenceMs), 0...2000),
            SettingsRow(words("Settings_ReleaseAfterPause.Header")).number(number(\.releaseAfterPauseSeconds), 0...3600),
        ]
        if camel.isLocalOutput(output.backend) {
            rows.append(SettingsRow(words("Output_GroupDelay"), note: words("Output_GroupDelayNote")).number(Binding {
                Double(Bridge.groupDelay(model.settings, output.backend, std.string(output.id)))
            } set: { ms in
                model.change { $0 = Bridge.withGroupDelay($0, output.backend, std.string(output.id), Int32(ms)) }
            }, -2000...2000))
        }
        return SettingsGroup(title: words("Output_Advanced"), rows: rows, folds: true)
    }
}

extension Words {
    func dsp(_ settings: Server.SettingsDto) -> String {
        var nodes = Bridge.dspOrder(settings).filter { node in
            switch node {
            case .Eq: settings.eq.enabled
            case .Crossfeed: settings.crossfeed.enabled
            default: settings.convolution.enabled && !settings.convolution.file.empty()
            }
        }.map { self($0.key) }
        if settings.mono { nodes.append(self("Dsp_NodeMono")) }
        var parts = nodes.isEmpty ? [] : [nodes.joined(separator: " → ")]
        let gain: String? = switch settings.replayGain.mode {
        case .Track: "Track"
        case .Album: "Album"
        case .Auto: "Auto"
        default: nil
        }
        if let gain { parts.append(self("Output_DspReplayGain", self("Settings_ReplayGain\(gain).Content"))) }
        return parts.isEmpty ? self("Output_DspNone") : parts.joined(separator: " · ")
    }
}
