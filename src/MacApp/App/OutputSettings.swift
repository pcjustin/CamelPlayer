// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI

struct EditedOutput: Identifiable, Equatable {
    let backend: camel.Backend
    let id: String
}

/// An AirPlay receiver being paired, and whether it goes on once it is.
struct Pairing: Identifiable {
    let id: String
    let label: String
    let code: Bool
    let enable: Bool
}

private extension Server.OutputRow {
    var key: String { String(Server.zoneId(backend, id)) }
    /// One that asks for a password or code, and can be used once it has it.
    var pairable: Bool { unsupported == "password" || unsupported == "code" }
}

/// Every output by its kind, each with its settings, its menu and whether it is a zone.
struct OutputsSettings: View {
    let model: AppModel
    /// As the user opened or closed them; a kind in use is open until then.
    @State private var opened: [camel.Backend: Bool] = [:]
    @State private var pairing: Pairing?
    @State private var adding = false
    @State private var refresh: (id: UInt64, run: UInt64)?
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words, zones = Zones(model.outputsShown, words)
        Note(words("Settings_OutputsNote.Text"))
        VStack(spacing: 4) {
            ForEach([camel.Backend.CoreAudio, .Wasapi, .Asio, .Ks, .Network, .HQPlayer], id: \.self) { kind in
                let rows = zones.outputs.filter { $0.backend == kind || kind == .Network && $0.backend == .AirPlay }
                if !rows.isEmpty || kind == .HQPlayer {
                    Folding(title: kind == .Network ? words("Output_NetworkGroup") : String(Bridge.backendText(kind)),
                            open: Binding { opened[kind] ?? rows.contains { $0.enabled || $0.selected } } set: { opened[kind] = $0 }) {
                        VStack(alignment: .leading, spacing: 4) {
                            ForEach(rows, id: \.key) { line($0, zones) }
                            if kind == .HQPlayer { LinkButton(words("Output_AddHQPlayer")) { adding = true } }
                        }
                    }
                }
            }
        }
        let refreshing = refresh.map { model.shown.run == $0.run && model.shown.command.id < $0.id } ?? false
        HStack(spacing: 8) {
            Button(words("Settings_Refresh.Content")) {
                var command = Server.Command()
                command.kind = .RefreshDevices
                let run = model.shown.run
                model.submit(command) { refresh = $0.map { ($0.id, run) } }
            }
            .buttonStyle(FilledButtonStyle()).disabled(refreshing)
            if refreshing { ProgressView().controlSize(.small) }
        }
            .sheet(item: Bindable(model).outputAsked) { OutputSheet(model: model, output: $0).environment(\.look, look) }
            .sheet(item: $pairing) { PairingSheet(model: model, pairing: $0).environment(\.look, look) }
            .sheet(isPresented: $adding) { HQPlayerSheet(model: model).environment(\.look, look) }
            .task { await model.askSameNames() }
    }

    private func line(_ row: Server.OutputRow, _ zones: Zones) -> some View {
        let words = model.words, label = row.backend == .AirPlay ? zones.menuLabel(row) : zones.label(row), state = state(row)
        return HStack(spacing: 8) {
            VStack(alignment: .leading, spacing: 0) {
                Text(label).fontWeight(row.selected ? .semibold : .regular).lineLimit(1).tooltip(label)
                if !state.isEmpty {
                    Text(state).font(TextStyle.caption.font).fixedSize(horizontal: false, vertical: true)
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .accessibilityElement(children: .combine)
            // A stereo pair has nothing to set.
            if !row.pair {
                Button { model.outputAsked = EditedOutput(backend: row.backend, id: String(row.id)) } label: { icon(.settings) }
                    .buttonStyle(SubtleButtonStyle()).help(words("Output_Settings"))
                    .accessibilityLabel(words("Output_ButtonOn", words("Output_Settings"), label))
            }
            MenuButton(style: SubtleButtonStyle(), entries: { menu(row, label) }) { icon(.moreHorizontal) }
                .help(words("Output_More")).accessibilityLabel(words("Output_ButtonOn", words("Output_More"), label))
            Toggle(words("Output_ButtonOn", words("Output_Enabled"), label), isOn: Binding { row.enabled } set: { on in
                if on, row.pairable { pair(row, label, enable: true) } else { Task { await model.turn(row, label, on: on) } }
            })
            .toggleStyle(.switch).labelsHidden().help(words("Output_Enabled"))
            // The output in use stays in the picker.
            .disabled(row.selected || !row.unsupported.empty() && !row.pairable)
        }
        .padding(EdgeInsets(top: 4, leading: 8, bottom: 4, trailing: 4))
        .background(look.color(row.selected ? .subtleFillColorSecondary : .subtleFillColorTransparent),
                    in: RoundedRectangle(cornerRadius: Corner.control))
    }

    private func icon(_ icon: Icon) -> some View { icon.text(size: 14).frame(width: 32, height: 32) }

    private func state(_ row: Server.OutputRow) -> String {
        let words = model.words
        let reason = !row.connected ? words("Device_NotConnected") : row.unsupported.empty() ? "" : words(Self.reason(String(row.unsupported)))
        return !row.selected ? reason : reason.isEmpty ? words("Output_InUse") : words("Output_InUseUnsupported", reason)
    }

    static func reason(_ told: String) -> String {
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
        let words = model.words
        var entries = [MenuEntry(title: words("Output_Rename"), icon: .rename) { Task { await model.askRename(row, label) } }]
        if row.pairable { entries.append(MenuEntry(title: words("Output_Pair")) { pair(row, label, enable: !row.selected) }) }
        if row.saved { entries.append(MenuEntry(title: words("Output_Delete"), icon: .delete) { Task { await model.askDelete(row, label) } }) }
        return entries
    }

    private func pair(_ row: Server.OutputRow, _ label: String, enable: Bool) {
        pairing = Pairing(id: String(row.id), label: label, code: row.unsupported == "code", enable: enable)
    }
}

extension AppModel {
    /// The Server's snapshot with the window's own settings, so that a change shows at once.
    var outputsShown: Server.Snapshot {
        var snapshot = shown
        snapshot.settings = settings
        return snapshot
    }

    private var rows: [Server.OutputRow] { Zones(outputsShown, words).outputs }

    /// Two outputs on may not show one name, and one that plays is turned off only once asked.
    func turn(_ row: Server.OutputRow, _ label: String, on: Bool) async {
        if !on, zone(row.key)?.playback.state == .Playing,
           await !Dialog.ask(words("Output_TurnOffTitle", label), words("Output_TurnOffText"), primary: words("Output_TurnOff"),
                             cancel: words("Reset_Cancel"), safe: true) { return }
        var enabled = row
        enabled.enabled = true
        if on, Server.nameTaken(Bridge.outputRows(settings, devices), enabled) { return await askOwnName(enabled, enable: true) }
        change { $0 = Bridge.withOutputEnabled($0, row, on, devices) }
    }

    /// Names apart two outputs that show one name, as a player renamed on itself may come to.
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

    /// Its queue goes with it, kept as a playlist first when asked to.
    func askDelete(_ row: Server.OutputRow, _ label: String) async {
        let id = row.key, queued = zone(id).map { !$0.queue.entries.empty() } ?? false
        let keep = NSButton(checkboxWithTitle: words("Output_DeleteKeepQueue"), target: nil, action: nil)
        keep.sizeToFit()
        guard await Dialog.ask(words("Output_DeleteTitle", label), words(queued ? "Output_DeleteQueueText" : "Output_DeleteText"),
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

    /// Nothing once the receiver took the password or code, else what to tell.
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

/// A sheet's title, what it holds and its buttons.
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

/// The receiver is sent what the user types, and the sheet stays until it has answered.
private struct PairingSheet: View {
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

private struct HQPlayerSheet: View {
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
            }
            if !portOk { wrong("Output_HQPlayerBadPort") }
            Text(words("Output_HQPlayerNote")).font(TextStyle.caption.font).fixedSize(horizontal: false, vertical: true)
        } buttons: {
            Button(words("Output_HQPlayerAdd")) {
                // Read here, as Return may press the button of an earlier keystroke.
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

// MARK: One output's settings

/// The rates, filter and DSD of the outputs that have them, with one meaning in each.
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

/// What can be changed, as each choice leaves the others a meaning or none.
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
        // DSD upsampling always takes DSD sources through the DSP, as mono does.
        dspOnDsd = dsd && !upsamples && !mono
        dspOnDsdShown = settings.dspOnDsd || mode != .Off || mono
        dsdPcmRate = !enabled || settings.fixedRate == 0 && settings.upsampling == .Off
    }
}

private func kilohertz(_ rate: UInt32) -> String { String(format: "%.1f kHz", Double(rate) / 1000) }

struct OutputSheet: View {
    let model: AppModel
    let output: EditedOutput
    @State private var advanced = false
    @Environment(\.dismiss) private var dismiss
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words, zones = Zones(model.outputsShown, words)
        let row = zones.outputs.first { $0.backend == output.backend && $0.id == std.string(output.id) }
        Sheet(title: row.map(zones.menuLabel) ?? "", width: 560) {
            ScrollView {
                VStack(alignment: .leading, spacing: 12) {
                    switch output.backend {
                    case .Network: network
                    case .HQPlayer: hqplayer
                    case .AirPlay: airplay
                    case .Wasapi: wasapi
                    case .Asio: asio(inUse: row?.selected == true)
                    case .Ks: ks
                    default: coreaudio
                    }
                    zone
                    dsp(zones)
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(.trailing, 16)
            }
            .frame(height: 520)
        } buttons: {
            Button(words("Output_SettingsClose")) { dismiss() }.buttonStyle(FilledButtonStyle()).keyboardShortcut(.cancelAction)
        }
    }

    /// The settings as they would be with this output in use.
    private var edited: Server.SettingsDto {
        Bridge.outputSettings(model.settings, output.backend, std.string(output.id), model.devices)
    }

    private func edit(_ change: (inout Server.SettingsDto) -> Void) {
        var edited = edited
        change(&edited)
        model.change { $0 = Bridge.withOutputSettings($0, edited, output.backend, std.string(output.id), model.devices) }
    }

    private func bind<Value>(_ path: WritableKeyPath<Server.SettingsDto, Value>) -> Binding<Value> {
        Binding { edited[keyPath: path] } set: { value in edit { $0[keyPath: path] = value } }
    }

    // MARK: Kinds

    @ViewBuilder private var coreaudio: some View {
        let words = model.words, settings = edited.coreaudio, enabled = !settings.shared
        Choice(name: words("Settings_WasapiShare.Header"), value: bind(\.coreaudio.shared),
               choices: [(false, words("Share_Exclusive")), (true, words("Share_Shared"))])
        Choice(name: words("Settings_WasapiSharedQuality.Header"), value: bind(\.coreaudio.sharedResampleQuality), choices: words.qualities)
            .disabled(enabled)
        rates(\.coreaudio, enabled: enabled)
        dsdOutput(\.coreaudio.dsdOutput, [(.Dop, words("Dsd_Dop")), (.Pcm, words("Dsd_Pcm"))])
        dsdPcmRate(\.coreaudio, enabled: enabled)
        maxPcm(\.coreaudio.maxSampleRate, follow: "Limit_FollowDevice").disabled(!enabled)
        maxDsd(\.coreaudio.maxDsdRate, follow: "Limit_FollowDevice").disabled(!enabled)
        timing(\.coreaudio.timing)
    }

    // Those of a Windows Server.
    @ViewBuilder private var wasapi: some View {
        let words = model.words, settings = edited.wasapi, enabled = !settings.shared
        Choice(name: words("Settings_WasapiShare.Header"), value: bind(\.wasapi.shared),
               choices: [(false, words("Share_Exclusive")), (true, words("Mac_ShareWindows"))])
        Choice(name: words("Settings_WasapiSharedQuality.Header"), value: bind(\.wasapi.sharedResampleQuality), choices: words.qualities)
        Choice(name: words("Settings_WasapiMode.Header"), value: bind(\.wasapi.eventDriven),
               choices: [(true, words("Mode_Event")), (false, words("Mode_Polling"))])
        sampleFormat(\.wasapi.sampleType)
        rates(\.wasapi, enabled: enabled)
        dsdOutput(\.wasapi.dsdOutput, [(.Dop, words("Dsd_Dop")), (.Pcm, words("Dsd_Pcm"))])
        dsdPcmRate(\.wasapi, enabled: enabled)
        maxPcm(\.wasapi.maxSampleRate, follow: "Limit_FollowDevice").disabled(!enabled)
        maxDsd(\.wasapi.maxDsdRate, follow: "Limit_FollowDevice").disabled(!enabled)
        timing(\.wasapi.timing) {
            Choice(name: words("Settings_Period.Header"), value: bind(\.wasapi.period),
                   choices: [(camel.WasapiPeriod.Default, words("Period_Default")), (.Minimum, words("Period_Minimum")), (.Custom, words("Period_Custom"))])
            NumberField(name: words("Settings_PeriodMs.Header"), value: bind(\.wasapi.customPeriodMs), range: 1...500)
                .disabled(settings.period != .Custom)
            NumberField(name: words("Settings_PollBuffer.Header"), value: bind(\.wasapi.pollBufferMs), range: 20...2000)
                .disabled(settings.eventDriven)
            priority(\.wasapi.mmcssTask, \.wasapi.mmcssPriority)
        }
    }

    @ViewBuilder private func asio(inUse: Bool) -> some View {
        let words = model.words
        // The driver's panel opens for the driver in use.
        Button(words("Settings_AsioPanel.Content")) { model.submit(.ShowControlPanel) }.buttonStyle(FilledButtonStyle()).disabled(!inUse)
        NumberField(name: words("Settings_AsioLeft.Header"), value: channel(\.asio.outLeft), range: 1...64)
        NumberField(name: words("Settings_AsioRight.Header"), value: channel(\.asio.outRight), range: 1...64)
        rates(\.asio, enabled: true)
        dsdOutput(\.asio.dsdOutput, [(.Native, words("Dsd_Native")), (.Dop, words("Dsd_Dop")), (.Pcm, words("Dsd_Pcm"))])
        dsdPcmRate(\.asio, enabled: true)
        maxPcm(\.asio.maxSampleRate, follow: "Limit_FollowDevice")
        maxDsd(\.asio.maxDsdRate, follow: "Limit_FollowDevice")
        timing(\.asio.timing) {
            NumberField(name: words("Settings_AsioBuffer.Header"), value: Binding { Double(edited.asio.bufferSize) } set: { size in
                edit { $0.asio.bufferSize = Int(size) }
            }, range: 0...65536)
        }
    }

    @ViewBuilder private var ks: some View {
        let words = model.words
        Choice(name: words("Settings_KsMode.Header"), value: bind(\.ks.mode),
               choices: [(camel.KsMode.Auto, words("KsMode_Auto")), (.WaveRtEvent, words("KsMode_RtEvent")), (.WaveRtPoll, words("KsMode_RtPoll")),
                         (.Standard, words("KsMode_Standard"))])
        sampleFormat(\.ks.sampleType)
        rates(\.ks, enabled: true)
        dsdOutput(\.ks.dsdOutput, [(.Dop, words("Dsd_Dop")), (.Pcm, words("Dsd_Pcm"))])
        dsdPcmRate(\.ks, enabled: true)
        maxPcm(\.ks.maxSampleRate, follow: "Limit_FollowDevice")
        maxDsd(\.ks.maxDsdRate, follow: "Limit_FollowDevice")
        Note(words("Settings_KsNote.Text"))
        timing(\.ks.timing) {
            NumberField(name: words("Settings_KsBuffer.Header"), value: bind(\.ks.bufferMs), range: 2...1000)
            NumberField(name: words("Settings_KsPacketCount.Header"), value: Binding { Double(edited.ks.packetCount) } set: { count in
                edit { $0.ks.packetCount = Int32(count) }
            }, range: 2...16)
            NumberField(name: words("Settings_KsPacketMs.Header"), value: bind(\.ks.packetMs), range: 1...200)
            priority(\.ks.mmcssTask, \.ks.mmcssPriority)
        }
    }

    private func channel(_ path: WritableKeyPath<Server.SettingsDto, Int32>) -> Binding<Double> {
        Binding { Double(edited[keyPath: path]) + 1 } set: { value in edit { $0[keyPath: path] = Int32(value) - 1 } }
    }

    private func sampleFormat(_ path: WritableKeyPath<Server.SettingsDto, Bridge.SampleChoice>) -> some View {
        let words = model.words, kept = bind(path)
        return Choice(name: words("Settings_SampleFormat.Header"), value: Binding { kept.wrappedValue.value } set: { type in
            kept.wrappedValue = type.map { Bridge.SampleChoice($0) } ?? Bridge.SampleChoice()
        }, choices: [(camel.audio.SampleType?.none, words("Format_Auto")), (.Int16, "16"), (.Int24, "24"), (.Int24In32, "24-in-32"), (.Int32, "32")])
    }

    @ViewBuilder private func priority(_ task: WritableKeyPath<Server.SettingsDto, camel.MmcssTask>,
                                       _ priority: WritableKeyPath<Server.SettingsDto, camel.MmcssPriority>) -> some View {
        let words = model.words
        Choice(name: words("Settings_MmcssTask.Header"), value: bind(task),
               choices: [(camel.MmcssTask.ProAudio, "Pro Audio"), (.Playback, "Playback"), (.Disabled, words("Mmcss_Disabled"))])
        Choice(name: words("Settings_MmcssPriority.Header"), value: bind(priority),
               choices: [(camel.MmcssPriority.Normal, words("Priority_Normal")), (.High, words("Priority_High")), (.Critical, words("Priority_Critical"))])
    }

    @ViewBuilder private var network: some View {
        let words = model.words
        rates(\.network, enabled: true)
        maxPcm(\.network.maxSampleRate, follow: "Limit_FollowPlayer")
        Choice(name: words("Settings_NetworkBits.Header"), value: bind(\.network.maxBits),
               choices: [(UInt32(0), words("Limit_FollowPlayer")), (16, "16-bit")])
        dsdOutput(\.network.dsdOutput, [(.Native, words("Dsd_Dsf")), (.Dop, words("Dsd_Dop")), (.Pcm, words("Dsd_Pcm"))])
        dsdPcmRate(\.network, enabled: true)
        maxDsd(\.network.maxDsdRate, follow: "Limit_FollowPlayer")
        Switch(name: words("Settings_NetworkGapless.Header"), text: words("Settings_NetworkGapless.OnContent"), on: bind(\.network.gapless))
        Note(words("Settings_NetworkGaplessNote.Text"))
        timing(\.network.timing)
    }

    @ViewBuilder private var hqplayer: some View {
        let words = model.words
        dsdOutput(\.hqplayer.dsdOutput, [(.Native, words("Dsd_DsfHQPlayer")), (.Pcm, words("Dsd_Pcm"))])
        Choice(name: words("Settings_DsdPcmRate.Header"), value: bind(\.hqplayer.dsdPcmRate), choices: Bridge.dsdPcmRates().map { ($0, kilohertz($0)) })
    }

    @ViewBuilder private var airplay: some View {
        let words = model.words
        Choice(name: words("Settings_AirPlayChannels.Header"), value: bind(\.airplay.channels),
               choices: [(camel.AirPlayChannels.Stereo, words("Channels_Stereo")), (.Left, words("Channels_Left")), (.Right, words("Channels_Right"))])
        Note(words("Settings_AirPlayChannelsNote.Text"))
    }

    // MARK: Shared parts

    @ViewBuilder private func rates<S: RateSettings>(_ path: WritableKeyPath<Server.SettingsDto, S>, enabled: Bool) -> some View {
        let words = model.words, settings = edited[keyPath: path], rules = RateRules(settings, enabled: enabled, mono: model.settings.mono)
        Choice(name: words("Settings_FixedRate.Header"), note: words("Settings_FixedRate.Description"), value: Binding {
            settings.fixedRate > 0 ? Int(settings.fixedRate) : -Int(settings.upsampling.rawValue)
        } set: { chosen in
            edit {
                $0[keyPath: path].fixedRate = UInt32(max(chosen, 0))
                $0[keyPath: path].upsampling = camel.Upsampling(rawValue: .init(max(-chosen, 0))) ?? .Off
            }
        }, choices: [(0, words("Rate_FollowFile")), (-Int(camel.Upsampling.IntegerHighest.rawValue), words("Rate_IntegerHighest")),
                     (-Int(camel.Upsampling.IntegerMultiple.rawValue), words("Rate_IntegerMultiple")),
                     (-Int(camel.Upsampling.AnyHighest.rawValue), words("Rate_AnyHighest"))]
            + Bridge.fixedRates().map { (Int($0), kilohertz($0)) })
            .disabled(!rules.rate)
        if rules.multiple {
            Choice(name: words("Settings_UpsamplingMultiple.Header"), value: bind(path.appending(path: \.upsamplingMultiple)),
                   choices: Bridge.upsamplingMultiples().map { ($0, "\($0)×") })
        }
        Choice(name: words("Settings_FilterQuality.Header"), value: bind(path.appending(path: \.filter.quality)), choices: words.qualities)
            .disabled(!rules.filter)
        Choice(name: words("Settings_FilterPhase.Header"), value: bind(path.appending(path: \.filter.phase)),
               choices: [(camel.FilterPhase.Linear, words("Phase_Linear")), (.Intermediate, words("Phase_Intermediate")), (.Minimum, words("Phase_Minimum"))])
            .disabled(!rules.shape)
        Choice(name: words("Settings_FilterPassband.Header"), value: bind(path.appending(path: \.filter.passband)),
               choices: [(camel.FilterPassband.Standard, words("Passband_Standard")), (.Steep, words("Passband_Steep")), (.Gentle, words("Passband_Gentle"))])
            .disabled(!rules.shape)
        if rules.upsamples {
            Choice(name: words("Settings_Modulator.Header"), value: bind(path.appending(path: \.filter.modulatorOrder)),
                   choices: Bridge.modulatorOrders().map { ($0, words("Modulator_Order\($0)")) })
        }
        dsdUpsampling(path, rules)
    }

    @ViewBuilder private func dsdUpsampling<S: RateSettings>(_ path: WritableKeyPath<Server.SettingsDto, S>, _ rules: RateRules) -> some View {
        let words = model.words, upsampling = edited[keyPath: path].dsdUpsampling
        // A set rate is the one both lists show.
        Choice(name: words("Settings_DsdUpsampling.Header"), value: Binding {
            upsampling.mode == .Set ? Int(upsampling.rate) : -Int(upsampling.mode.rawValue)
        } set: { chosen in
            edit {
                $0[keyPath: path].dsdUpsampling.mode = chosen > 0 ? .Set : camel.DsdUpsampling(rawValue: .init(-chosen)) ?? .Off
                if chosen > 0 { $0[keyPath: path].dsdUpsampling.rate = UInt32(chosen) }
            }
        }, choices: [(0, words("DsdUpsampling_Off")), (-Int(camel.DsdUpsampling.Highest.rawValue), words("DsdUpsampling_Highest")),
                     (-Int(camel.DsdUpsampling.Multiple.rawValue), words("DsdUpsampling_Multiple"))]
            + Bridge.dsdSetRates().map { (Int($0), "DSD\($0)") })
            .disabled(!rules.dsdUpsampling)
        if rules.dsdMultiple {
            Choice(name: words("Settings_DsdUpsamplingMultiple.Header"), value: bind(path.appending(path: \.dsdUpsampling.multiple)),
                   choices: Bridge.dsdMultiples().map { ($0, "\($0)×") })
        }
        if rules.upsamples {
            Switch(name: words("Settings_PcmAsDsd.Header"), text: words("Settings_PcmAsDsd.OnContent"), on: bind(path.appending(path: \.dsdUpsampling.pcm)))
        }
        if rules.pcmDsdRate {
            Choice(name: words("Settings_PcmDsdRate.Header"), value: bind(path.appending(path: \.dsdUpsampling.rate)),
                   choices: Bridge.dsdSetRates().map { ($0, "DSD\($0)") })
                .disabled(!rules.pcmDsdRateFree)
        }
        let dspOnDsd = bind(path.appending(path: \.dspOnDsd))
        Switch(name: words("Settings_DspOnDsd.Header"), text: words("Settings_DspOnDsd.OnContent"),
               on: Binding { rules.dspOnDsdShown } set: { dspOnDsd.wrappedValue = $0 })
            .disabled(!rules.dspOnDsd)
    }

    private func dsdOutput(_ path: WritableKeyPath<Server.SettingsDto, camel.DsdOutput>, _ choices: [(camel.DsdOutput, String)]) -> some View {
        // Where only DoP is, native DSD is read as it.
        let kept = bind(path)
        return Choice(name: model.words("Settings_DsdOutput.Header"), value: Binding {
            choices.contains { $0.0 == kept.wrappedValue } ? kept.wrappedValue : choices[0].0
        } set: { kept.wrappedValue = $0 }, choices: choices)
    }

    private func dsdPcmRate<S: RateSettings>(_ path: WritableKeyPath<Server.SettingsDto, S>, enabled: Bool) -> some View {
        Choice(name: model.words("Settings_DsdPcmRate.Header"), value: bind(path.appending(path: \.dsdPcmRate)),
               choices: Bridge.dsdPcmRates().map { ($0, kilohertz($0)) })
            .disabled(!RateRules(edited[keyPath: path], enabled: enabled, mono: model.settings.mono).dsdPcmRate)
    }

    private func maxPcm(_ path: WritableKeyPath<Server.SettingsDto, UInt32>, follow: String) -> some View {
        Choice(name: model.words("Settings_MaxPcmRate.Header"), note: model.words("Settings_MaxPcmRate.Description"), value: bind(path),
               choices: [(UInt32(0), model.words(follow))] + Bridge.fixedRates().map { ($0, kilohertz($0)) })
    }

    private func maxDsd(_ path: WritableKeyPath<Server.SettingsDto, UInt32>, follow: String) -> some View {
        Choice(name: model.words("Settings_MaxDsdRate.Header"), note: model.words("Settings_MaxDsdRate.Description"), value: bind(path),
               choices: [(UInt32(0), model.words(follow))] + Bridge.maxDsdRates().map { ($0, "DSD\($0)") })
    }

    private func timing(_ path: WritableKeyPath<Server.SettingsDto, camel.PlaybackTiming>,
                        @ViewBuilder _ own: () -> some View = { EmptyView() }) -> some View {
        let words = model.words
        func number(_ part: WritableKeyPath<camel.PlaybackTiming, UInt32>) -> Binding<Double> {
            let kept = bind(path.appending(path: part))
            return Binding { Double(kept.wrappedValue) } set: { kept.wrappedValue = UInt32($0) }
        }
        let own = own()
        return Folding(title: words("Settings_Advanced.Header"), open: $advanced) {
            VStack(alignment: .leading, spacing: 12) {
                own
                NumberField(name: words("Settings_Predecode.Header"), note: words("Settings_Predecode.Description"),
                            value: number(\.predecodeSeconds), range: 1...60)
                NumberField(name: words("Settings_FormatSilence.Header"), value: number(\.formatChangeSilenceMs), range: 0...2000)
                NumberField(name: words("Settings_ReleaseAfterPause.Header"), value: number(\.releaseAfterPauseSeconds), range: 0...3600)
            }
        }
    }

    @ViewBuilder private var zone: some View {
        let words = model.words
        GroupHeader(words("Output_Zone"))
        Switch(name: words("Output_ZoneAutoplay"), text: words(edited.autoplay ? "Output_ZoneAutoplayOn" : "Output_ZoneAutoplayOff"),
               on: bind(\.autoplay))
        Switch(name: words("Output_ZoneCrossfade"), text: words("Output_ZoneCrossfadeOn"), on: bind(\.crossfade.enabled))
        NumberField(name: words("Output_ZoneCrossfadeSeconds"), value: bind(\.crossfade.seconds), range: 1...10, step: 0.5)
            .disabled(!edited.crossfade.enabled)
        if camel.isLocalOutput(output.backend) {
            NumberField(name: words("Output_GroupDelay"), value: Binding {
                Double(Bridge.groupDelay(model.settings, output.backend, std.string(output.id)))
            } set: { ms in
                model.change { $0 = Bridge.withGroupDelay($0, output.backend, std.string(output.id), Int32(ms)) }
            }, range: -2000...2000)
            Note(words("Output_GroupDelayNote"))
        }
    }

    @ViewBuilder private func dsp(_ zones: Zones) -> some View {
        let words = model.words
        GroupHeader(words("Output_Dsp"))
        Text(words.dsp(edited)).fixedSize(horizontal: false, vertical: true)
        let others = zones.outputs.filter { ($0.enabled || $0.selected) && !($0.backend == output.backend && $0.id == std.string(output.id)) }
        HStack(spacing: 8) {
            MenuButton(style: FilledButtonStyle(), entries: {
                others.map { other in
                    MenuEntry(title: zones.menuLabel(other)) {
                        let from = Bridge.outputSettings(model.settings, other.backend, other.id, model.devices)
                        edit { $0 = Bridge.withDspOf($0, from) }
                    }
                }
            }) { Text(words("Output_CopyDspFrom")) }
                .disabled(others.isEmpty)
            Button(words("Output_DspAllOff")) { edit { $0 = Bridge.withoutDsp($0) } }.buttonStyle(FilledButtonStyle())
        }
    }
}

extension Words {
    /// What an output's DSP has on: its nodes in order, then ReplayGain.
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
