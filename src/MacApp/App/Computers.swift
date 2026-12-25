// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import ServiceManagement
import SwiftUI

/// What another device did to the music the window follows, or to all of it; what was done before is passed over.
struct Changes {
    private var known = false
    private var zone = std.string()
    private var change: UInt64 = 0, transfer: UInt64 = 0, notice: UInt64 = 0

    /// The key of what to say, the change, and the zone or output it names.
    mutating func take(_ told: Server.Snapshot, own: String) -> (key: String, change: Server.ZoneChange, name: String)? {
        func find(_ id: std.string) -> Server.ZoneSnapshot? { told.zones.first { $0.id == id } }
        let followed = find(told.selectedZone), latest = followed?.change.serial ?? 0, own = std.string(own)
        var said: (key: String, change: Server.ZoneChange, name: String)?
        if known {
            if told.selectedZone != zone {
                // The queue followed went to another zone, and the window with it.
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

/// The other CamelPlayers on the network, and the one this Mac controls (docs/Plan.md §17.8).
@MainActor
@Observable
final class Computers {
    private(set) var link = Bridge.LinkState.Connected
    var said: String?
    private(set) var others: [Server.FoundServer] = []
    /// The CamelPlayer a start did not reach.
    var sought = ""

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
        guard link == .Connected else { return }
        let name = now.serverName
        if !name.isEmpty, name != String(model.settings.controlled.name) { model.change { $0.controlled.name = std.string(name) } }
        // A Control point older than its Server offers to update itself.
        if !offered, now.serverVersion.compare(appVersion, options: .numeric) == .orderedDescending {
            offered = true
            Task { await model.updates.check(asked: true) }
        }
    }

    var lost: (title: String, text: String)? {
        let words = model.words, name = String(model.settings.controlled.name), theirs = model.link?.serverVersion ?? ""
        return switch link {
        case .Connected: nil
        case .Refused: (words("Link_RefusedTitle", name), words("Link_RefusedText"))
        case .ServerTooOld: (words("Control_ServerTooOldTitle", name), words("Control_ServerTooOldText", theirs, appVersion))
        case .ThisTooOld: (words("Control_ThisTooOldTitle", name), words("Control_ThisTooOldText", theirs, appVersion))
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

/// "host" or "host:port", as typed.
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

/// One level up, of a Windows computer's path or a Mac's: a drive goes to the drives, a share to its computer's shares.
func folderAbove(_ path: String) -> String {
    var path = path
    while path.count > 3, path.hasSuffix("\\") || path.hasSuffix("/") { path.removeLast() }
    if path.count <= 3, path.dropFirst().first == ":" { return "" }
    guard let cut = path.lastIndex(where: { $0 == "\\" || $0 == "/" }), path.distance(from: path.startIndex, to: cut) >= 2 else { return "" }
    let above = String(path[..<cut])
    return above.count == 2 && above.hasSuffix(":") ? above + "\\" : above
}

/// A CamelPlayer to control being chosen, `preferred` already.
struct PairAsk: Identifiable {
    var preferred = ""
    let id = UUID()
}

extension AppModel {
    /// Another computer's CamelPlayer is controlled: its music, library and outputs are there.
    var elsewhere: Bool { opening == .open && link?.filesHere == false }
    var answers: Bool { computers.link == .Connected }
    var title: String { elsewhere ? words("Title_On", String(settings.controlled.name)) : "CamelPlayer" }

    /// Whether the Server does what a later version of it added.
    func serves(_ feature: String) -> Bool { link?.serves(feature) ?? true }

    /// What stops as CamelPlayer quits: nothing of the Server it controls.
    var zonesStopping: [String] { elsewhere ? [] : zonesPlaying }

    private func control(_ role: camel.Role, _ target: camel.ControlledServer) async {
        change { ($0.role, $0.controlled) = (role, target) }
        await link?.waitIdle()
        restart()
    }

    /// CamelPlayer starts again as a Control point, its own queues kept.
    func control(_ target: camel.ControlledServer) async {
        // Paired again with the one it lost.
        if elsewhere, target.id == settings.controlled.id { return answers ? () : restart() }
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

    /// In place of a CamelPlayer that a start did not reach: this Mac's own, or another found, which must need no code.
    func startOver(_ found: Server.FoundServer? = nil) async {
        guard let found else {
            _ = Bridge.saveRole(.Play, settings.controlled)
            return await open()
        }
        let asked = Handed(value: (found.target, settings.ownName.empty() ? Bridge.computerName() : settings.ownName))
        computers.sought = String(found.announced.name)
        do {
            let paired = try await ServerLink.answer { _ in Bridge.pairWith(asked.value.0, asked.value.1, std.string()) }
            if !paired.refused.empty() { return fail(.needsCode) }
        } catch { return fail(.unreached) }
        _ = Bridge.saveRole(.Control, found.target)
        await open()
    }

    /// Asks once to open at login, as CamelPlayer is controlled only while it runs.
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

    /// Names the devices it cuts off, this one among them.
    func stopControl() async {
        let cut = ((try? await link?.read { bridge, _ in bridge.pairedDevices() }) ?? []).filter(\.connected).map(words.device)
        let text = cut.isEmpty ? words("Control_StopNone") : words("Control_StopCut", cut.joined(separator: "\n"))
        let title = elsewhere ? words("Control_StopTitleOn", String(settings.controlled.name)) : words("Control_StopTitle")
        if await Dialog.ask(title, text, primary: words("Control_StopButton"), cancel: words("Reset_Cancel"), safe: true) {
            change { $0.allowControl = false }
        }
    }

    /// The Server finds the release itself; what stops there is said first, and one that only an administrator may update
    /// is left to its own computer.
    func updateServer() async {
        let words = words, name = String(settings.controlled.name), close = words("Update_Close")
        do {
            guard let update = try await link?.read({ bridge, _ in bridge.serverUpdate() }) else { return }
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
            _ = try await link?.read { bridge, _ in bridge.updateServer() }
            let told = NSAlert(), title = words("UpdateServer_FailedTitle", name)
            (told.messageText, told.informativeText) = (title, words("UpdateServer_Started", name, version))
            told.addButton(withTitle: close)
            Task {
                guard let runs = await versionOnceBack() else { return }
                let undone = runs.compare(version, options: .numeric) == .orderedAscending
                let text = undone ? words("UpdateServer_Undone", name, runs, version) : words("UpdateServer_Done", name, runs)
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

    /// The version of the Server controlled, once it has been lost and answers again; nothing when another takes its place.
    private func versionOnceBack() async -> String? {
        guard let asked = link else { return nil }
        var lost = false
        while link === asked {
            let version = asked.serverVersion
            if asked.state != .Connected { lost = true } else if lost, !version.isEmpty { return version }
            try? await Task.sleep(for: .milliseconds(200))
        }
        return nil
    }
}

extension Words {
    func device(_ device: Bridge.PairedDevice) -> String { device.own ? self("Paired_This", String(device.name)) : String(device.name) }
}

// MARK: Settings

/// This computer and others: its role, who may control it and who does.
struct ComputersSettings: View {
    let model: AppModel
    @Environment(\.look) private var look
    @State private var pairing: PairAsk?
    @State private var own = ""
    @State private var name = ""
    @State private var nameSaid = ""
    @State private var reach: String?
    @State private var devices: [Bridge.PairedDevice]?
    @State private var updating = false
    @FocusState private var naming: Bool

    private struct Asked: Equatable { let allowed: Bool, name: String }

    var body: some View {
        let words = model.words, elsewhere = model.elsewhere, controlled = model.settings.controlled
        Text(elsewhere ? words("Role_Control", String(controlled.name), "\(controlled.host):\(controlled.port)") : words("Role_Play"))
            .fixedSize(horizontal: false, vertical: true)
        if !elsewhere {
            named("Settings_OwnName.Header", $own, placeholder: String(Bridge.computerName())) {
                let name = std.string(own.trimmed)
                if name != model.settings.ownName { model.change { $0.ownName = name } }
            }
            .onChange(of: String(model.settings.ownName), initial: true) { own = $1 }
            Note(words("Settings_OwnNameText.Text"))
        }
        HStack(spacing: 8) {
            Button(words("Settings_ControlAnother.Content")) { pairing = PairAsk() }
            if elsewhere {
                Button(words("Settings_PlayHere.Content")) { Task { await model.playHere() } }
                Button(words("Settings_UpdateServer.Content")) {
                    updating = true
                    Task {
                        await model.updateServer()
                        updating = false
                    }
                }
                .disabled(updating || !model.answers)
            }
        }
        .buttonStyle(FilledButtonStyle())
        .pairs(model, $pairing)
        Switch(name: words("Settings_AllowControl.Header"),
               text: elsewhere ? words("Control_AllowOn", String(controlled.name)) : words("Control_Allow"),
               on: Binding { model.settings.allowControl } set: { on in
            Task { on ? await model.allowControl() : await model.stopControl() }
        })
        .disabled(!model.answers)
        .task(id: Asked(allowed: model.settings.allowControl, name: String(model.settings.ownName))) { await follow() }
        if model.settings.allowControl {
            if !elsewhere {
                if let reach { Note(reach.isEmpty ? words("Control_NotServed") : words("Control_Address", reach)).textSelection(.enabled) }
                Note(words("Mac_ControlNetwork"))
            }
            if let devices { paired(devices) }
        }
    }

    private func named(_ key: String, _ text: Binding<String>, placeholder: String = "", _ take: @escaping () -> Void) -> some View {
        Labelled(name: model.words(key)) {
            HStack(spacing: 8) {
                TextField(model.words(key), text: text, prompt: Text(placeholder)).textFieldStyle(.roundedBorder).frame(width: 320)
                    .accessibilityLabel(model.words(key))
                    .onSubmit(take)
                Button(model.words("Settings_RenameDevice.Content"), action: take).buttonStyle(FilledButtonStyle())
            }
        }
    }

    @ViewBuilder private func paired(_ devices: [Bridge.PairedDevice]) -> some View {
        let words = model.words
        if let this = devices.first(where: \.own) {
            named("Settings_DeviceName.Header", $name) { Task { await rename() } }.focused($naming)
                .onChange(of: String(this.name), initial: true) { if !naming { name = $1 } }
            if !nameSaid.isEmpty { Text(nameSaid).foregroundStyle(look.color(.systemFillColorCritical)).fixedSize(horizontal: false, vertical: true) }
        }
        GroupHeader(words("Settings_PairedDevices.Text"))
        if devices.isEmpty { Note(words("Paired_None")) }
        ForEach(devices, id: \.id) { device in
            HStack(spacing: 12) {
                Text(line(device)).frame(maxWidth: .infinity, alignment: .leading).fixedSize(horizontal: false, vertical: true)
                Button(words("Paired_Revoke")) { Task { await revoke(device) } }.buttonStyle(FilledButtonStyle())
                    .accessibilityLabel(words("Paired_RevokeTitle", words.device(device)))
            }
        }
        HStack(spacing: 8) {
            Button(words("Settings_ShowPairingCode.Content")) { Task { await showCode() } }
            Button(words("Settings_ResetOwner.Content")) { Task { await resetOwner() } }
        }
        .buttonStyle(FilledButtonStyle())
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

    /// The paired devices, read again while the card is shown.
    private func follow() async {
        (reach, devices) = (nil, nil)
        guard model.settings.allowControl, let link = model.link else { return }
        if link.filesHere { reach = await link.reach() }
        while !Task.isCancelled {
            await read()
            try? await Task.sleep(for: .seconds(2))
        }
    }

    /// One that cannot be read, as while the Server is out of reach, leaves the list shown.
    private func read() async {
        if let found = try? await model.link?.read({ bridge, _ in bridge.pairedDevices() }) { devices = found }
    }

    private func rename() async {
        let words = model.words, asked = name.trimmed
        guard !asked.isEmpty else { return }
        do {
            let free = try await model.link?.read { bridge, _ in bridge.renameDevice(std.string(asked)) } ?? ""
            nameSaid = free.isEmpty ? "" : words("Pair_NameTaken", asked)
            if !free.isEmpty { name = free }
        } catch { nameSaid = words("Pair_RenameFailed") }
        if !nameSaid.isEmpty { AccessibilityNotification.Announcement(nameSaid).post() }
        await read()
    }

    private func showCode() async {
        let words = model.words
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
        await read()
    }

    private func revoke(_ device: Bridge.PairedDevice) async {
        let words = model.words, name = words.device(device), id = device.id
        guard await Dialog.ask(words("Paired_RevokeTitle", name), device.own ? words("Paired_RevokeSelfText") : words("Paired_RevokeText", name),
                               primary: words("Paired_Revoke"), cancel: words("Reset_Cancel"), safe: true) else { return }
        _ = try? await model.link?.read { bridge, _ in bridge.revokeDevice(id) }
        await read()
    }

    private func resetOwner() async {
        let words = model.words, names = (devices ?? []).map(words.device)
        let text = names.isEmpty ? words("Paired_ResetEmpty") : words("Paired_ResetText", names.joined(separator: "\n"))
        guard await Dialog.ask(words("Paired_ResetTitle"), text, primary: words("Paired_Reset"), cancel: words("Reset_Cancel"), safe: true) else { return }
        _ = try? await model.link?.read { bridge, _ in bridge.resetOwner() }
        await read()
    }
}

// MARK: Pairing

extension View {
    /// The pairing sheet, then the question of what controlling the one chosen stops.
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

/// The CamelPlayers on the network, or a typed address. A code is asked for once the other needs one, and another name when
/// a device paired with it has this Mac's.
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
            // One chosen in the zone picker is tried at once.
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
        guard let paired = try? await ServerLink.answer({ _ in Bridge.pairWith(asked.value.0, asked.value.1, asked.value.2) }) else {
            return say(words("Pair_Unreached", "\(target.host):\(target.port)"))
        }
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

// MARK: Folders

/// Adds music folders: this Mac's by its own panel, another computer's chosen among those its CamelPlayer reaches.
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
