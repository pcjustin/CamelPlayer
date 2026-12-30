// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import ServiceManagement
import SwiftUI

struct Changes {
    private var known = false
    private var zone = std.string()
    private var change: UInt64 = 0, transfer: UInt64 = 0, notice: UInt64 = 0

    mutating func take(_ told: Server.Snapshot, own: String) -> (key: String, change: Server.ZoneChange, name: String)? {
        func find(_ id: std.string) -> Server.ZoneSnapshot? { told.zones.first { $0.id == id } }
        let followed = find(told.selectedZone), latest = followed?.change.serial ?? 0, own = std.string(own)
        var said: (key: String, change: Server.ZoneChange, name: String)?
        if known {
            if told.selectedZone != zone {
                if told.transfer.serial != transfer, told.transfer.from == zone, told.transfer.to == told.selectedZone,
                   let from = find(zone), from.change.device != own {
                    said = ("Change_moved", from.change, followed.map { String($0.name) } ?? "")
                }
            } else if let followed, latest > change, followed.change.device != own {
                said = ("Change_\(followed.change.kind)", followed.change, "")
            }
            if told.notice.serial > notice, told.notice.device != own {
                said = ("Change_\(told.notice.kind)", told.notice, String(told.notice.zone))
            }
        }
        (known, zone, change, transfer, notice) = (true, told.selectedZone, latest, told.transfer.serial, told.notice.serial)
        return said
    }
}

@MainActor
@Observable
final class Computers {
    private(set) var link = Bridge.LinkState.Connected
    var said: String?
    private(set) var others: [Server.FoundServer] = []
    var sought = ""
    var updating = false

    @ObservationIgnored private unowned let model: AppModel
    @ObservationIgnored private var changes = Changes()
    @ObservationIgnored private var pauseTold = false
    @ObservationIgnored private var finding = false
    @ObservationIgnored private var offered = false

    init(_ model: AppModel) { self.model = model }

    func take(_ told: Server.Snapshot) {
        if pauseTold, told.zones.first(where: { $0.id == told.selectedZone })?.playback.state == .Playing { (said, pauseTold) = (nil, false) }
        guard let said = changes.take(told, own: model.link?.device ?? "") else { return }
        pauseTold = said.key == "Change_paused" || said.key == "Change_stopped"
        let by = said.change.name.empty() ? model.settings.controlled.name : said.change.name
        self.said = model.words(said.key, String(by), said.name)
    }

    func watch() {
        guard let now = model.link, !now.filesHere else { return }
        if now.state != link { link = now.state }
        if link == .ThisTooOld, !offered {
            offered = true
            Task { await model.updates.check(asked: true) }
        }
        guard link == .Connected else { return }
        let name = now.serverName
        if !name.isEmpty, name != String(model.settings.controlled.name) { model.change { $0.controlled.name = std.string(name) } }
    }

    var remedy: [(title: String, act: () -> Void)] {
        switch link {
        case .ServerTooOld where !updating:
            [(model.words("Settings_UpdateServer.Content"), { [model] in Task { await model.updateServer() } })]
        case .ThisTooOld where model.updates.line == nil:
            [(model.words("Control_UpdateThis"), { [model] in Task { await model.updates.check(asked: true) } })]
        default: []
        }
    }

    var lost: (title: String, text: String)? {
        let words = model.words, name = String(model.settings.controlled.name), theirs = model.link?.serverVersion ?? ""
        return switch link {
        case .Connected: nil
        case .Refused: (words("Link_RefusedTitle", name), words("Link_RefusedText"))
        case .ServerTooOld: (words("Control_ServerTooOldTitle", name), words("Control_ServerTooOldText", theirs, appVersion))
        case .ThisTooOld:
            (words("Control_ThisTooOldTitle", name), words("Control_ThisTooOldText", theirs, appVersion)
                + (model.updates.line == nil && !model.updates.checkSaid.isEmpty ? "\n" + model.updates.checkSaid : ""))
        default: (words("Link_LostTitle", name), words("Link_LostText"))
        }
    }

    func find() async {
        if finding { return }
        finding = true
        defer { finding = false }
        guard let found = try? await ServerLink.answer({ _ in Bridge.findComputers() }) else { return }
        let offered = model.opening == .open && !model.elsewhere || link == .Refused
        let controlled = offered ? std.string() : model.settings.controlled.id
        others = found.filter { $0.announced.id != controlled }
    }
}

extension Server.FoundServer {
    var target: camel.ControlledServer {
        camel.ControlledServer(id: announced.id, name: announced.name, host: address, port: announced.port)
    }
}

func notPaired(with target: camel.ControlledServer, _ error: Error, _ words: Words) -> String {
    let name = String(target.name.empty() ? target.host : target.name)
    return switch error as? ServerFault {
    case .serverTooOld(let theirs):
        words("Control_ServerTooOldTitle", name) + "\n" + words("Control_ServerTooOldText", theirs, appVersion)
    case .thisTooOld(let theirs):
        words("Control_ThisTooOldTitle", name) + "\n" + words("Control_ThisTooOldText", theirs, appVersion)
    default: words("Pair_Unreached", "\(target.host):\(target.port)")
    }
}

func typedAddress(_ text: String) -> camel.ControlledServer? {
    var target = camel.ControlledServer()
    var host = text.trimmed
    if let colon = host.lastIndex(of: ":") {
        guard let port = UInt16(host[host.index(after: colon)...]), port > 0 else { return nil }
        target.port = port
        host = String(host[..<colon])
    }
    target.host = std.string(host)
    return host.isEmpty ? nil : target
}

func folderAbove(_ path: String) -> String {
    var path = path
    while path.count > 3, path.hasSuffix("\\") || path.hasSuffix("/") { path.removeLast() }
    if path.count <= 3, path.dropFirst().first == ":" { return "" }
    guard let cut = path.lastIndex(where: { $0 == "\\" || $0 == "/" }), path.distance(from: path.startIndex, to: cut) >= 2 else { return "" }
    let above = String(path[..<cut])
    return above.count == 2 && above.hasSuffix(":") ? above + "\\" : above
}

struct PairAsk: Identifiable {
    var preferred = ""
    let id = UUID()
}

extension AppModel {
    var elsewhere: Bool { opening == .open && link?.filesHere == false }
    var answers: Bool { computers.link == .Connected }
    var mustUpdate: Bool {
        if case .failed(.thisTooOld) = opening { return true }
        return computers.link == .ThisTooOld
    }
    var title: String { elsewhere ? words("Title_On", String(settings.controlled.name)) : "CamelPlayer" }

    func serves(_ feature: String) -> Bool { link?.serves(feature) ?? true }

    var zonesStopping: [String] { elsewhere ? [] : zonesPlaying }

    private func control(_ role: camel.Role, _ target: camel.ControlledServer) async {
        change { ($0.role, $0.controlled) = (role, target) }
        await link?.waitIdle()
        restart()
    }

    func control(_ target: camel.ControlledServer) async {
        if elsewhere, target.id == settings.controlled.id { return answers ? () : await control(.Control, target) }
        var text = words("Pair_SwitchText")
        let playing = zonesStopping, connected = link?.connected ?? []
        if !playing.isEmpty { text += "\n\n" + words("Pair_SwitchPlaying", playing.joined(separator: "\n")) }
        if !connected.isEmpty { text += "\n\n" + words("Pair_SwitchConnected", connected.joined(separator: "\n")) }
        if await Dialog.ask(words("Pair_SwitchTitle", String(target.name)), text, primary: words("Pair_SwitchButton"),
                            cancel: words("Reset_Cancel")) { await control(.Control, target) }
    }

    func playHere() async {
        if await Dialog.ask(words("PlayHere_Title"), words("PlayHere_Text", String(settings.controlled.name)),
                            primary: words("PlayHere_Button"), cancel: words("Reset_Cancel")) { await control(.Play, settings.controlled) }
    }

    func startOver(_ found: Server.FoundServer? = nil) async {
        guard let found else {
            _ = Bridge.saveRole(.Play, settings.controlled)
            return await open()
        }
        let asked = Handed(value: (found.target, settings.ownName.empty() ? Bridge.computerName() : settings.ownName))
        computers.sought = String(found.announced.name)
        wait()
        do {
            let paired = try await ServerLink.answer { _ in Bridge.pairWith(asked.value.0, asked.value.1, std.string()) }
            if !paired.refused.empty() { return fail(.needsCode) }
        } catch {
            guard let fault = error as? ServerFault, fault.isOfVersions else { return fail(.unreached) }
            return fail(fault)
        }
        _ = Bridge.saveRole(.Control, found.target)
        await open()
    }

    func allowControl() async {
        change { $0.allowControl = true }
        guard !elsewhere, SMAppService.mainApp.status != .enabled, !settings.startWithWindowsAsked else { return }
        let login = await Dialog.ask(words("Control_StartTitle"), words("Control_StartText"), primary: words("Control_StartButton"),
                                     cancel: words("Control_NotNow"))
        if login {
            do { try SMAppService.mainApp.register() } catch { Bridge.logLine(std.string("login item: \(error)")) }
        }
        change { $0.startWithWindowsAsked = true }
    }

    func stopControl() async {
        let cut = ((try? await link?.read { bridge, _ in bridge.pairedDevices() }) ?? []).filter(\.connected).map(words.device)
        let text = cut.isEmpty ? words("Control_StopNone") : words("Control_StopCut", cut.joined(separator: "\n"))
        let title = elsewhere ? words("Control_StopTitleOn", String(settings.controlled.name)) : words("Control_StopTitle")
        if await Dialog.ask(title, text, primary: words("Control_StopButton"), cancel: words("Reset_Cancel"), safe: true) {
            change { $0.allowControl = false }
        }
    }

    func updateServer() async {
        let words = words, name = String(settings.controlled.name), close = words("Update_Close"), known = link
        computers.updating = true
        defer { computers.updating = false }
        do {
            let asked = if let known, answers { known } else { try await ServerLink.openToUpdate() }
            let update = try await asked.read { bridge, _ in bridge.serverUpdate() }
            let version = String(update.release)
            if version.isEmpty {
                return await Dialog.tell(words("UpdateServer_UpToDateTitle", name), words("UpdateServer_UpToDateText", String(update.version)), close: close)
            }
            if update.administrator {
                return await Dialog.tell(words("UpdateServer_AdministratorTitle", name), words("UpdateServer_AdministratorText", version), close: close)
            }
            var text = words("UpdateServer_Text")
            for (key, names) in [("UpdateServer_Playing", update.playing), ("UpdateServer_Connected", update.connected)] where !names.empty() {
                text += "\n\n" + words(key, names.map { String($0) }.joined(separator: "\n"))
            }
            guard await Dialog.ask(words("UpdateServer_Title", name, version), text, primary: words("UpdateServer_Button"),
                                   cancel: words("Reset_Cancel")) else { return }
            _ = try await asked.read { bridge, _ in bridge.updateServer() }
            let told = NSAlert(), title = words("UpdateServer_FailedTitle", name)
            (told.messageText, told.informativeText) = (title, words("UpdateServer_Started", name, version))
            told.addButton(withTitle: close)
            Task {
                guard let runs = await versionOnceBack(asked, while: known) else { return }
                let undone = runs.compare(version, options: .numeric) == .orderedAscending
                let text = undone ? words("UpdateServer_Undone", name, runs, version) : words("UpdateServer_Done", name, runs)
                if asked !== known {
                    if told.window.isVisible { told.window.sheetParent?.endSheet(told.window) }
                    if undone { await Dialog.tell(title, text, close: close) }
                    await asked.close()
                    return known == nil ? await open() : restart()
                }
                if told.window.isVisible {
                    told.informativeText = text
                    told.layout()
                } else if undone {
                    await Dialog.tell(title, text, close: close)
                }
            }
            await Dialog.show(told)
        } catch {
            await Dialog.tell(words("UpdateServer_FailedTitle", name), words("UpdateServer_Failed", name, words.why(error)), close: close)
        }
    }

    private func versionOnceBack(_ asked: ServerLink, while known: ServerLink?) async -> String? {
        let before = opening
        var lost = false
        while link === known, opening == before {
            let version = asked.serverVersion
            if asked.state == .Lost { lost = true } else if lost, !version.isEmpty { return version }
            try? await Task.sleep(for: .milliseconds(200))
        }
        return nil
    }
}

extension Words {
    func device(_ device: Bridge.PairedDevice) -> String { device.own ? self("Paired_This", String(device.name)) : String(device.name) }
}

private struct NameField: View {
    let name: String
    let kept: String
    var placeholder = ""
    let button: String
    let take: (String) async -> String?
    @State private var text = ""
    @FocusState private var focused: Bool

    var body: some View {
        HStack(spacing: 8) {
            TextField(name, text: $text, prompt: Text(placeholder)).textFieldStyle(.roundedBorder).labelsHidden().frame(width: 200)
                .accessibilityLabel(name).focused($focused).onSubmit(send)
            Button(button, action: send).buttonStyle(FilledButtonStyle()).accessibilityLabel("\(button), \(name)")
        }
        .onChange(of: kept, initial: true) { if !focused { text = $1 } }
    }

    private func send() { Task { if let free = await take(text.trimmed) { text = free } } }
}

private struct TokenField: View {
    let name: String
    let button: String
    let take: (String) async -> Bool
    @State private var token = ""
    @State private var asking = false

    var body: some View {
        HStack(spacing: 8) {
            SecureField(name, text: $token).textFieldStyle(.roundedBorder).labelsHidden().frame(width: 200).onSubmit(send)
            Button(button, action: send).buttonStyle(FilledButtonStyle()).disabled(token.trimmed.isEmpty || asking)
        }
    }

    private func send() {
        let typed = token.trimmed
        guard !typed.isEmpty, !asking else { return }
        asking = true
        Task {
            if await take(typed) { token = "" }
            asking = false
        }
    }
}

extension SettingsPages {
    var connections: SettingsPage {
        let elsewhere = model.elsewhere, controlled = settings.controlled, controls = SettingsOwner.controlled
        var role = [SettingsRow(elsewhere ? words("Role_Control", String(controlled.name), "\(controlled.host):\(controlled.port)") : words("Role_Play"),
                                words: words("Settings_ControlAnother.Content")).with {
            Flow(spacing: 8) {
                Button(words("Settings_ControlAnother.Content")) { state.computer = PairAsk() }.buttonStyle(FilledButtonStyle())
                if elsewhere {
                    Button(words("Settings_PlayHere.Content")) { Task { await model.playHere() } }.buttonStyle(FilledButtonStyle())
                    Button(words("Settings_UpdateServer.Content")) {
                        state.updating = true
                        Task {
                            await model.updateServer()
                            state.updating = false
                        }
                    }
                    .buttonStyle(FilledButtonStyle()).disabled(state.updating || !model.answers)
                }
            }
        }]
        let own = state.devices?.first(where: \.own)
        if !elsewhere {
            role.append(SettingsRow(words("Settings_OwnName.Header"), note: words("Settings_OwnNameText.Text")).with(named: true) {
                NameField(name: words("Settings_OwnName.Header"), kept: String(settings.ownName), placeholder: String(Bridge.computerName()),
                          button: words("Settings_RenameDevice.Content")) { typed in
                    let name = std.string(typed)
                    if name != model.settings.ownName { model.change { $0.ownName = name } }
                    return typed
                }
            })
        }
        if let own {
            role.append(SettingsRow(words("Settings_DeviceName.Header"), note: state.nameSaid).with(named: true) {
                NameField(name: words("Settings_DeviceName.Header"), kept: String(own.name), button: words("Settings_RenameDevice.Content")) { await rename($0) }
            })
        }
        let online = SettingsGroup(title: words("Settings_OnlineServices"), owner: .this, rows: [
            SettingsRow(words("Settings_Discord.OnContent"), note: discord).toggle(model.setting(\.discord.enabled) { $0.discord.enabled = $1 }),
            SettingsRow(words("Settings_DiscordCovers.OnContent"), note: words("Settings_DiscordCoversNote.Text"), folds: true,
                        enabled: settings.discord.enabled)
                .toggle(model.setting(\.discord.covers) { $0.discord.covers = $1 }),
        ])
        return SettingsPage(title: words("Settings_Connections"), groups: [
            SettingsGroup(title: words("Settings_Role"), owner: .this, rows: role),
            SettingsGroup(title: words("Settings_ControlByOthers"), owner: controls, rows: control),
            online,
            SettingsGroup(owner: controls, rows: (model.serves("listenBrainz") ? listenBrainz : []) + [
                SettingsRow(words("Settings_ArtistPictures.OnContent"))
                    .toggle(model.setting { $0.artistPictures == .Allowed } _: { $0.artistPictures = $1 ? .Allowed : .Refused }),
            ]),
            resetConnections(),
        ])
    }

    private var control: [SettingsRow] {
        let elsewhere = model.elsewhere, allowed = settings.allowControl
        let reach = state.reach.map { $0.isEmpty ? words("Control_NotServed") : words("Control_Address", $0) }
        let note = allowed && !elsewhere ? [reach, words("Mac_ControlNetwork")].compactMap { $0 }.joined(separator: "\n") : ""
        let allow = SettingsRow(elsewhere ? words("Control_AllowOn", String(settings.controlled.name)) : words("Control_Allow"), note: note,
                                enabled: model.answers)
            .toggle(Binding { allowed } set: { on in Task { on ? await model.allowControl() : await model.stopControl() } })
        guard allowed, let devices = state.devices else { return [allow] }
        let code = SettingsRow(words("Settings_CodeRequired"), note: words("Settings_CodeRequiredNote"), enabled: model.answers)
            .toggle(Binding { state.codeRequired } set: { required in Task { await requireCode(required) } })
        return [allow] + (model.serves("pairingCodeChoice") ? [code] : []) + devices.map { device in
            SettingsRow(line(device), id: "device \(device.id)").with {
                Button(words("Paired_Revoke")) { Task { await revoke(device) } }.buttonStyle(FilledButtonStyle())
                    .accessibilityLabel(words("Paired_RevokeTitle", words.device(device)))
            }
        } + [
            SettingsRow(words("Settings_PairedDevices.Text"), note: devices.isEmpty ? words("Paired_None") : state.codeRequired ? words("Settings_PairedNote") : "").with {
                if state.codeRequired {
                    Button(words("Settings_ShowPairingCode.Content")) { Task { await showCode() } }.buttonStyle(FilledButtonStyle())
                }
                Button(words("Settings_ResetOwner.Content")) { Task { await resetOwner() } }.buttonStyle(FilledButtonStyle())
            },
        ]
    }

    private func line(_ device: Bridge.PairedDevice) -> String {
        let words = model.words, name = words.device(device)
        guard device.connected else {
            let day = DateFormatter()
            (day.locale, day.dateFormat) = (Locale(identifier: "en_US_POSIX"), "yyyy-MM-dd")
            return words("Paired_Since", name, day.string(from: Date(timeIntervalSince1970: Double(device.paired) / 1000)))
        }
        guard let zone = model.zone(String(device.zone)) else { return words("Paired_Connected", name) }
        return words("Paired_ConnectedZone", name, Zones(model.shown, words).name(zone))
    }

    private func rename(_ asked: String) async -> String? {
        guard !asked.isEmpty else { return nil }
        var free = ""
        do {
            free = try await model.link?.read { bridge, _ in bridge.renameDevice(std.string(asked)) } ?? ""
            state.nameSaid = free.isEmpty ? "" : words("Pair_NameTaken", asked)
        } catch { state.nameSaid = words("Pair_RenameFailed") }
        if !state.nameSaid.isEmpty { announce(state.nameSaid) }
        await state.readDevices(model)
        return free.isEmpty ? nil : free
    }

    private func showCode() async {
        do {
            let code = try await model.link?.read { bridge, _ in bridge.pairingCode() } ?? ""
            let digits = NSTextField(labelWithString: "\(code.prefix(3)) \(code.dropFirst(3))")
            (digits.font, digits.isSelectable) = (.monospacedDigitSystemFont(ofSize: 34, weight: .semibold), true)
            digits.setAccessibilityLabel(code)
            digits.sizeToFit()
            await Dialog.tell(words("Pairing_CodeTitle"), words("Pairing_CodeText"), close: words("Pairing_Done"), accessory: digits)
        } catch {
            await Dialog.tell(words("Pairing_CodeTitle"), words("Pairing_Failed", words.why(error)), close: words("Pairing_Done"))
        }
        await state.readDevices(model)
    }

    private func requireCode(_ required: Bool) async {
        state.codeRequired = required
        _ = try? await model.link?.read { bridge, _ in bridge.requireCode(required) }
        await state.readDevices(model)
    }

    private func revoke(_ device: Bridge.PairedDevice) async {
        let name = words.device(device), id = device.id
        let text = switch (device.own, state.codeRequired) {
        case (true, true): words("Paired_RevokeSelfText")
        case (true, false): words("Paired_RevokeSelfNoCodeText")
        case (false, true): words("Paired_RevokeText", name)
        case (false, false): words("Paired_RevokeNoCodeText", name)
        }
        guard await Dialog.ask(words("Paired_RevokeTitle", name), text,
                               primary: words("Paired_Revoke"), cancel: words("Reset_Cancel"), safe: true) else { return }
        _ = try? await model.link?.read { bridge, _ in bridge.revokeDevice(id) }
        await state.readDevices(model)
    }

    private func resetOwner() async {
        let names = (state.devices ?? []).map(words.device)
        let text = names.isEmpty ? words("Paired_ResetEmpty") : words("Paired_ResetText", names.joined(separator: "\n"))
        guard await Dialog.ask(words("Paired_ResetTitle"), text, primary: words("Paired_Reset"), cancel: words("Reset_Cancel"), safe: true) else { return }
        _ = try? await model.link?.read { bridge, _ in bridge.resetOwner() }
        await state.readDevices(model)
    }

    private var listenBrainz: [SettingsRow] {
        let status = state.listenBrainz, connected = !status.user.empty()
        let on = SettingsRow(words("Settings_ListenBrainz.OnContent"), note: words("Settings_ListenBrainzNote.Text"), folds: true)
            .toggle(model.setting(\.listenBrainz) { $0.listenBrainz = $1 })
        guard settings.listenBrainz else { return [on] }
        guard connected else {
            let name = words("ListenBrainz_Token")
            return [on, SettingsRow(name, note: state.listenBrainzSaid.isEmpty ? words("ListenBrainz_TokenNote") : state.listenBrainzSaid,
                                    enabled: model.answers).with(named: true) {
                TokenField(name: name, button: words("ListenBrainz_Connect")) { await connectListenBrainz($0) }
            }]
        }
        var said: [String] = []
        if status.problem == .TokenRefused { said.append(words("ListenBrainz_TokenRefused")) }
        if status.problem == .Unreachable { said.append(words("ListenBrainz_Unreachable")) }
        if status.waiting > 0 { said.append(words("ListenBrainz_Waiting", String(status.waiting))) }
        return [on, SettingsRow(words("ListenBrainz_Connected", String(status.user)), id: "listenBrainzUser", note: said.joined(separator: " "),
                                enabled: model.answers)
                .button(words("ListenBrainz_Disconnect")) { Task { _ = await connectListenBrainz("") } }]
    }

    private func connectListenBrainz(_ token: String) async -> Bool {
        do {
            guard let link = model.link else { return false }
            let told = try await link.read { bridge, _ in bridge.connectListenBrainz(std.string(token)) }
            state.listenBrainz = told
            state.listenBrainzSaid = switch told.problem {
            case .TokenRefused: words("ListenBrainz_TokenRefused")
            case .Unreachable: words("ListenBrainz_NotChecked")
            default: ""
            }
        } catch { state.listenBrainzSaid = words("ListenBrainz_NotChecked") }
        if !state.listenBrainzSaid.isEmpty { announce(state.listenBrainzSaid) }
        return state.listenBrainzSaid.isEmpty
    }

    private var discord: String {
        let status = state.discord
        var parts: [String] = []
        if status.connection == .Connected { parts.append(words("Discord_Connected")) }
        if status.connection == .Searching { parts.append(words("Discord_Searching")) }
        switch status.cover {
        case .Downloading: parts.append(words("Discord_CoverDownloading"))
        case .Starting: parts.append(words("Discord_CoverStarting"))
        case .Ready: parts.append(words("Discord_CoverReady"))
        case .Failed: parts.append(words("Discord_CoverFailed", String(status.coverError)))
        default: break
        }
        return parts.joined(separator: " ")
    }
}

extension SettingsState {
    func followDevices(_ model: AppModel) async {
        (reach, devices) = (nil, nil)
        guard model.settings.allowControl, let link = model.link else { return }
        if link.filesHere { reach = await link.reach() }
        while !Task.isCancelled {
            await readDevices(model)
            try? await Task.sleep(for: .seconds(2))
        }
    }

    func readDevices(_ model: AppModel) async {
        if let found = try? await model.link?.read({ bridge, _ in bridge.pairedDevices() }) { devices = found }
        if let required = try? await model.link?.read({ bridge, _ in bridge.codeRequired() }) { codeRequired = required }
    }
}

extension View {
    func pairs(_ model: AppModel, _ asked: Binding<PairAsk?>) -> some View { modifier(Pairs(model: model, asked: asked)) }
}

private struct Pairs: ViewModifier {
    let model: AppModel
    @Binding var asked: PairAsk?
    @State private var chosen: camel.ControlledServer?

    func body(content: Content) -> some View {
        content.sheet(item: $asked) {
            guard let target = chosen else { return }
            chosen = nil
            Task { await model.control(target) }
        } content: { PairSheet(model: model, preferred: $0.preferred, chosen: $chosen).environment(\.look, model.look) }
    }
}

private struct PairSheet: View {
    let model: AppModel
    let preferred: String
    @Binding var chosen: camel.ControlledServer?
    @State private var found: [Server.FoundServer] = []
    @State private var selected: String?
    @State private var looking = false
    @State private var address = ""
    @State private var name = ""
    @State private var code = ""
    @State private var asksCode = false
    @FocusState private var codeFocused: Bool
    @State private var working = false
    @State private var connecting: Task<Void, Never>?
    @State private var problem = ""
    @Environment(\.dismiss) private var dismiss
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words
        VStack(alignment: .leading, spacing: 12) {
            Text(words("Pair_Title")).font(TextStyle.subtitle.font).accessibilityAddTraits(.isHeader)
            Text(words("Pair_Found"))
            if !found.isEmpty {
                ScrollView {
                    VStack(spacing: 2) {
                        ForEach(found.map { (id: String($0.announced.id), text: "\($0.announced.name) · \($0.address):\($0.announced.port)") }, id: \.id) { server in
                            Button { (selected, address) = (server.id, "") } label: {
                                Text(server.text).frame(maxWidth: .infinity, alignment: .leading).padding(.horizontal, 12).frame(height: 36)
                            }
                            .buttonStyle(SubtleButtonStyle(selected: server.id == selected))
                            .accessibilityAddTraits(server.id == selected ? .isSelected : [])
                        }
                    }
                }
                .frame(maxHeight: 180).fixedSize(horizontal: false, vertical: true)
            }
            if looking || found.isEmpty { Note(words(looking ? "Pair_Looking" : "Pair_NoneFound")) }
            Button(words("Pair_LookAgain")) { Task { await look() } }.buttonStyle(FilledButtonStyle()).disabled(looking)
            field("Pair_Address", $address, placeholder: words("Pair_AddressPlaceholder"))
                .onChange(of: address) { if !address.trimmed.isEmpty { selected = nil } }
            field("Pair_Name", $name)
            if asksCode {
                field("Pair_Code", $code).focused($codeFocused).onAppear { codeFocused = true }
                    .onChange(of: code) { code = String(code.prefix(6)) }
            }
            if working { Note(words("Pair_Working")) } else if !problem.isEmpty {
                Text(problem).foregroundStyle(look.color(.systemFillColorCritical)).fixedSize(horizontal: false, vertical: true)
            }
            HStack(spacing: 8) {
                Button(words("Pair_Connect")) { connecting = Task { await pair() } }
                    .buttonStyle(FilledButtonStyle(accent: true)).keyboardShortcut(.defaultAction).disabled(working)
                Button(words("Reset_Cancel")) { dismiss() }.buttonStyle(FilledButtonStyle()).keyboardShortcut(.cancelAction)
            }
            .frame(maxWidth: .infinity, alignment: .trailing)
        }
        .padding(24)
        .frame(width: 480)
        .font(TextStyle.body.font)
        .foregroundStyle(look.color(.textFillColorPrimary))
        .background(look.color(.solidBackgroundFillColorBase))
        .task {
            let own = model.settings.ownName
            name = String(own.empty() ? Bridge.computerName() : own)
            show(model.computers.others)
            if !preferred.isEmpty, selected == preferred { await pair() }
            await look()
        }
        .onDisappear { connecting?.cancel() }
    }

    private func field(_ key: String, _ text: Binding<String>, placeholder: String = "") -> some View {
        Labelled(name: model.words(key)) {
            TextField(model.words(key), text: text, prompt: Text(placeholder)).textFieldStyle(.roundedBorder)
                .accessibilityLabel(model.words(key))
        }
    }

    private func show(_ servers: [Server.FoundServer]) {
        found = servers
        let ids = servers.map { String($0.announced.id) }
        if address.trimmed.isEmpty, selected.map(ids.contains) != true { selected = ids.contains(preferred) ? preferred : ids.first }
    }

    private func look() async {
        looking = true
        await model.computers.find()
        show(model.computers.others)
        looking = false
    }

    private func pair() async {
        guard !working, chosen == nil else { return }
        let words = model.words
        let target: camel.ControlledServer
        if !address.trimmed.isEmpty {
            guard let typed = typedAddress(address) else { return problem = words("Pair_Unreached", address.trimmed) }
            target = typed
        } else if let server = found.first(where: { String($0.announced.id) == selected }) { target = server.target } else {
            return problem = words("Pair_ChooseOne")
        }
        working = true
        defer { working = false }
        let called = name.trimmed.isEmpty ? String(Bridge.computerName()) : name.trimmed
        let asked = Handed(value: (target, std.string(called), std.string(code.trimmed)))
        let paired: Bridge.Pairing
        do {
            paired = try await ServerLink.answer { _ in Bridge.pairWith(asked.value.0, asked.value.1, asked.value.2) }
        } catch { return say(notPaired(with: target, error, words)) }
        guard !Task.isCancelled else { return }
        switch String(paired.refused) {
        case "":
            chosen = paired.server
            dismiss()
        case "self":
            let device = paired.device
            _ = try? await model.link?.read { bridge, _ in bridge.revokeDevice(device) }
            say(words("Pair_Self"))
        case "nameTaken":
            say(words("Pair_NameTaken", called))
            name = String(paired.suggestion)
        case "stopped":
            asksCode = true
            let time = DateFormatter()
            (time.locale, time.dateFormat) = (Locale(identifier: "en_US_POSIX"), "HH:mm")
            say(words("Pair_Stopped", time.string(from: Date(timeIntervalSince1970: Double(paired.until + 59999) / 1000))))
        case "wrongCode":
            asksCode = true
            say(words("Pair_WrongCode"))
        case "codeNeeded":
            asksCode = true
            say(words("Pair_CodeNeeded"))
        default: say(words("Pair_Unreached", String(target.host)))
        }
    }

    private func say(_ text: String) {
        problem = text
        AccessibilityNotification.Announcement(text).post()
    }
}

struct AddFolderButton: View {
    let model: AppModel
    @State private var choosing = false
    @State private var browsing = false

    var body: some View {
        Button(model.words("Settings_AddFolder.Content")) { if model.elsewhere { browsing = true } else { choosing = true } }
            .buttonStyle(FilledButtonStyle(accent: true))
            .fileImporter(isPresented: $choosing, allowedContentTypes: [.folder], allowsMultipleSelection: true) { chosen in
                if case .success(let folders) = chosen { Task { await model.addFolders(folders.map { $0.path(percentEncoded: false) }) } }
            }
            .sheet(isPresented: $browsing) { ServerFolderSheet(model: model).environment(\.look, model.look) }
    }
}

private struct ServerFolderSheet: View {
    let model: AppModel
    @State private var path = ""
    @State private var listed: [Server.ServerFolder] = []
    @State private var problem = ""
    @State private var asked = 0
    @Environment(\.dismiss) private var dismiss
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words
        VStack(alignment: .leading, spacing: 12) {
            Text(words("ServerFolder_Title", String(model.settings.controlled.name))).font(TextStyle.subtitle.font).accessibilityAddTraits(.isHeader)
            Text(words("ServerFolder_Note")).fixedSize(horizontal: false, vertical: true)
            Labelled(name: words("ServerFolder_Path")) {
                HStack(spacing: 8) {
                    TextField(words("ServerFolder_Path"), text: $path, prompt: Text(words("ServerFolder_PathPlaceholder"))).textFieldStyle(.roundedBorder)
                        .accessibilityLabel(words("ServerFolder_Path"))
                        .onSubmit { open(path.trimmed) }
                    Button(words("ServerFolder_Up")) { open(folderAbove(path.trimmed)) }.buttonStyle(FilledButtonStyle())
                }
            }
            ScrollView {
                LazyVStack(spacing: 0) {
                    ForEach(listed.map { (path: String($0.pathUtf8), name: String($0.name)) }, id: \.path) { folder in
                        Button { open(folder.path) } label: {
                            Text(folder.name).lineLimit(1).frame(maxWidth: .infinity, alignment: .leading).padding(.horizontal, 12).frame(height: 32)
                        }
                        .buttonStyle(SubtleButtonStyle())
                    }
                }
            }
            .frame(height: 260)
            .overlay { RoundedRectangle(cornerRadius: Corner.control).strokeBorder(look.color(.cardStrokeColorDefault)) }
            .accessibilityElement(children: .contain).accessibilityLabel(words("ServerFolder_List"))
            if !problem.isEmpty { Text(problem).foregroundStyle(look.color(.systemFillColorCritical)).fixedSize(horizontal: false, vertical: true) }
            HStack(spacing: 8) {
                Button(words("ServerFolder_Add")) {
                    let chosen = path.trimmed
                    dismiss()
                    Task { await model.addFolders([chosen]) }
                }
                .buttonStyle(FilledButtonStyle(accent: true)).disabled(path.trimmed.isEmpty)
                Button(words("Reset_Cancel")) { dismiss() }.buttonStyle(FilledButtonStyle()).keyboardShortcut(.cancelAction)
            }
            .frame(maxWidth: .infinity, alignment: .trailing)
        }
        .padding(24)
        .frame(width: 520)
        .font(TextStyle.body.font)
        .foregroundStyle(look.color(.textFillColorPrimary))
        .background(look.color(.solidBackgroundFillColorBase))
        .onAppear { open("") }
    }

    private func open(_ folder: String) {
        (path, problem) = (folder, "")
        asked += 1
        let asked = asked
        Task {
            let found = try? await model.link?.read { bridge, _ in bridge.serverFolders(std.string(folder)) }
            guard asked == self.asked else { return }
            listed = found ?? []
            if found == nil { problem = model.words("ServerFolder_Unreadable", folder) }
        }
    }
}
