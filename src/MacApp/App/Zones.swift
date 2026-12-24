// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import SwiftUI

/// The zones as the picker and the bar name them.
struct Zones {
    let snapshot: Server.Snapshot
    let words: Words
    let outputs: [Server.OutputRow]

    init(_ snapshot: Server.Snapshot, _ words: Words) {
        (self.snapshot, self.words) = (snapshot, words)
        // A Mac's own Server lists Windows' default device too.
        let mac = snapshot.devices.wasapi.empty()
        outputs = Bridge.outputRows(snapshot.settings, snapshot.devices).filter {
            !(mac && $0.backend == .Wasapi && $0.id.empty() && !$0.enabled && !$0.selected)
        }
    }

    /// The zone the window follows first, then the others in the Server's order.
    var all: [Server.ZoneSnapshot] {
        let zones = Array(snapshot.zones)
        return zones.filter { $0.id == snapshot.selectedZone } + zones.filter { $0.id != snapshot.selectedZone }
    }

    func output(of zone: Server.ZoneSnapshot) -> Server.OutputRow? {
        outputs.first { $0.backend == zone.backend && $0.id == zone.output }
    }

    func label(_ row: Server.OutputRow) -> String {
        if !row.alias.empty() { return String(row.alias) }
        if row.id.empty() { return words("Device_Default") }
        // An HQPlayer is known by its address, which its name may not tell.
        if row.backend == .HQPlayer {
            return row.name.empty() || row.name == row.id ? String(row.id) : "\(row.name) · \(row.id)"
        }
        return row.name.empty() ? words("Device_NotConnected") : String(row.name)
    }

    /// With its kind, as one DAC may be reached in several ways.
    func menuLabel(_ row: Server.OutputRow) -> String {
        let label = label(row)
        return !row.alias.empty() || row.id.empty() ? label : "\(label) (\(Bridge.backendText(row.backend)))"
    }

    func menuText(_ row: Server.OutputRow) -> String {
        let label = menuLabel(row), refuses = String(row.unsupported)
        if !row.connected { return words("Output_Offline", label) }
        if ["password", "code"].contains(refuses) { return words("Output_MenuPairing", label) }
        return refuses.isEmpty ? label : words("Output_Unsupported", label)
    }

    /// A zone's name and, of a group, how many play with it, shown whole however much of the name is cut.
    func parts(_ zone: Server.ZoneSnapshot) -> (name: String, others: String) {
        guard let output = output(of: zone) else { return (String(zone.name), "") }
        if zone.playback.receivers.size() > 1 {
            let others = "+ \(zone.playback.receivers.size() - 1)", name = String(zone.name)
            return (name.hasSuffix(" " + others) ? String(name.dropLast(others.count + 1)) : name, others + " (AirPlay)")
        }
        if zone.playback.members.size() > 1 { return (label(output), "+ \(zone.playback.members.size() - 1)") }
        return (menuLabel(output), "")
    }

    func name(_ zone: Server.ZoneSnapshot) -> String {
        let parts = parts(zone)
        return parts.others.isEmpty ? parts.name : "\(parts.name) \(parts.others)"
    }

    var selectedLabel: String { outputs.first(where: \.selected).map(menuLabel) ?? "" }

    func member(_ id: std.string) -> String {
        outputs.first { Server.zoneId($0.backend, $0.id) == id }.map(menuLabel) ?? String(id)
    }

    /// The zone that holds another's device, by its own name; the default output has none.
    func holder(_ id: std.string) -> String {
        guard let zone = snapshot.zones.first(where: { $0.id == id }) else { return String(id) }
        return zone.name.empty() ? words("Device_Default") : String(zone.name)
    }

    /// Why the zone cannot play, or its state with its track; nothing for a stopped one.
    func detail(_ zone: Server.ZoneSnapshot) -> String {
        let playback = zone.playback
        var state: String, told: String?
        if output(of: zone)?.connected == false { state = words("Zone_Offline") }
        else if !zone.inUseBy.empty() { state = words("Zone_InUseBy", holder(zone.inUseBy)) }
        else {
            let shown = PlayState(playback, zone.backend, words)
            state = playback.state == .Stopped && !shown.error && !shown.waits ? "" : shown.said
            let place = Bridge.placeOf(zone.queue.entries, zone.queueEntryId)
            if playback.state != .Stopped, place >= 0 {
                let entry = Bridge.entryAt(zone.queue.entries, place)
                let title = entry.title.empty() ? fileTitle(String(Bridge.pathOf(entry))) : String(entry.title)
                told = entry.artist.empty() ? title : "\(title) — \(entry.artist)"
            }
        }
        for member in playback.members {
            if let lost = member.lost.value {
                let gone = words("Zone_MemberLost", self.member(member.id),
                                 words.reason(lost, String(member.detail), zone.backend) ?? words.error(lost))
                state = state.isEmpty ? gone : "\(gone) · \(state)"
            }
        }
        return [state, told ?? ""].filter { !$0.isEmpty }.joined(separator: " · ")
    }
}

extension camel.Backend {
    /// The kind of device a zone plays to.
    var icon: Icon {
        switch self {
        case .Network: .router
        case .AirPlay: .cast
        case .HQPlayer: .options
        default: .speakerBox
        }
    }
}

/// The zone whose group is being chosen.
struct Grouping: Identifiable { let id: String }

extension AppModel {
    func zone(_ id: String) -> Server.ZoneSnapshot? { shown.zones.first { $0.id == std.string(id) } }

    private func submit(_ kind: Server.CommandKind, zone: String) {
        var command = Server.Command()
        command.kind = kind
        command.zone = std.string(zone)
        submit(command)
    }

    func pause(zone: String) { submit(.Pause, zone: zone) }

    /// Every zone keeps its queue and goes on playing.
    func select(zone: Server.ZoneSnapshot) {
        if zone.id != shown.selectedZone { chooseOutput(zone.backend, String(zone.output)) }
    }

    /// Each other zone takes the queue; one whose device another zone holds is greyed and says which.
    func transferEntries(from: String) -> [MenuEntry] {
        let zones = Zones(shown, words), source = std.string(from)
        return shown.zones.filter { $0.id != source }.map { zone in
            let held = !zone.inUseBy.empty() && zone.inUseBy != source, name = zones.name(zone), id = String(zone.id)
            return MenuEntry(title: held ? "\(name) · \(words("Zone_InUseBy", zones.holder(zone.inUseBy)))" : name, enabled: !held) {
                Task { await self.transfer(from: from, to: id) }
            }
        }
    }

    /// The queue goes to the other zone, in place of its own once asked, and the window follows it there.
    func transfer(from: String, to: String) async {
        guard let target = zone(to) else { return }
        let name = Zones(shown, words).name(target)
        if !target.queue.entries.empty() {
            let keep = NSButton(checkboxWithTitle: words("Zone_TransferKeepQueue"), target: nil, action: nil)
            keep.sizeToFit()
            guard await Dialog.ask(words("Zone_TransferReplaceTitle", name), words("Zone_TransferReplaceText"),
                                   primary: words("Zone_TransferReplace"), cancel: words("Reset_Cancel"), safe: true, accessory: keep)
            else { return }
            // Its queue is not replaced unsaved.
            if keep.state == .on, await !saveQueue(named: words("Output_DeletedQueueName", name), zone: to) { return }
        }
        let follow = std.string(from) == shown.selectedZone
        var command = Server.Command()
        (command.kind, command.zone, command.target) = (.Transfer, std.string(from), std.string(to))
        submit(command)
        if follow { select(zone: target) }
    }

    func group(_ zone: String, with others: [String]) {
        var command = Server.Command()
        (command.kind, command.zone) = (.GroupZones, std.string(zone))
        for other in others { command.zones.push_back(std.string(other)) }
        submit(command)
    }

    func zoneMenu(_ zone: Server.ZoneSnapshot, settings: @escaping @MainActor () -> Void,
                  close: @escaping @MainActor () -> Void) -> [MenuEntry] {
        let zones = Zones(shown, words), id = String(zone.id), from = String(shown.selectedZone)
        var entries: [MenuEntry] = []
        if zone.playback.state != .Stopped {
            let playing = zone.playback.state == .Playing
            entries.append(MenuEntry(title: words(playing ? "Tip_Pause" : "Tip_Play"), icon: playing ? .pause : .play) {
                self.submit(playing ? .Pause : .Play, zone: id)
            })
        }
        if zone.id == shown.selectedZone {
            let others = transferEntries(from: id)
            entries.append(MenuEntry(title: words("Zone_Transfer"), icon: .arrowSwap,
                                     enabled: !zone.queue.entries.empty() && !others.isEmpty, children: others))
        } else {
            let held = !zone.inUseBy.empty() && zone.inUseBy != shown.selectedZone
            entries.append(MenuEntry(title: words("Zone_TransferHere"), icon: .arrowSwap,
                                     enabled: !shown.queue.entries.empty() && !held) {
                close()
                Task { await self.transfer(from: from, to: id) }
            })
        }
        if let output = zones.output(of: zone), !output.pair {
            entries.append(MenuEntry(title: words("Zone_OutputSettings"), icon: .settings) {
                close()
                self.outputAsked = EditedOutput(backend: output.backend, id: String(output.id))
                self.settingsAsked = .outputs
                settings()
            })
        }
        guard zone.backend == .AirPlay || camel.isLocalOutput(zone.backend) else { return entries }
        let groupable = !Bridge.groupRows(shown, zone).empty()
        entries.append(MenuEntry(title: words("Zone_Group"), icon: .peopleTeam, enabled: groupable) {
            close()
            self.grouping = Grouping(id: id)
        })
        // The member whose clock the others keep to.
        if zone.playback.members.size() > 1 {
            entries.append(MenuEntry(title: words("Zone_Clock"), icon: .timer, children: zone.playback.members.map { member in
                MenuEntry(title: zones.member(member.id), checked: member.clock) {
                    self.change { $0 = Bridge.withGroupClock($0, std.string(id), member.id) }
                }
            }))
        }
        return entries
    }
}

/// Every zone with what it plays; a click has the window follow it.
struct ZonePicker: View {
    let model: AppModel
    @Binding var shown: Bool
    @Environment(\.look) private var look
    @Environment(\.openSettings) private var openSettings

    var body: some View {
        let words = model.words, zones = Zones(model.shown, words), listed = zones.all.filter { zones.output(of: $0) != nil }
        VStack(alignment: .leading, spacing: 0) {
            if model.elsewhere {
                Text(model.title).font(TextStyle.bodyStrong.font).padding(EdgeInsets(top: 4, leading: 11, bottom: 0, trailing: 11))
            }
            ForEach(Array(listed.enumerated()), id: \.element.id) { index, zone in
                let selected = zone.id == model.shown.selectedZone
                if index < 2 {
                    Text(words(selected ? "Zone_Controlling" : "Zone_Others")).font(TextStyle.caption.font)
                        .foregroundStyle(look.color(.textFillColorSecondary))
                        .padding(EdgeInsets(top: index == 0 ? 4 : 8, leading: 11, bottom: 4, trailing: 11))
                        .accessibilityAddTraits(.isHeader)
                }
                ZoneLine(model: model, zone: zone, zones: zones, selected: selected) { shown = false }
            }
            Rectangle().fill(look.color(.dividerStrokeColorDefault)).frame(height: 1).padding(.vertical, 4)
            HStack(spacing: 0) {
                foot(.pause, "Zone_PauseAll", enabled: model.shown.zones.contains { $0.playback.state == .Playing }) { model.submit(.PauseAll) }
                foot(.settings, "Output_MenuSettings", enabled: true) {
                    shown = false
                    model.settingsAsked = .outputs
                    openSettings()
                }
            }
            others
        }
        .padding(4)
        .frame(width: 360)
        .accessibilityElement(children: .contain)
        .accessibilityLabel(words("Zone_PickerName"))
        .task { await model.askSameNames() }
        .task { await model.computers.find() }
    }

    /// The other CamelPlayers to control and, on a Control point, playing here again.
    @ViewBuilder private var others: some View {
        let words = model.words, found = model.computers.others.map { (id: String($0.announced.id), name: String($0.announced.name)) }
        if !found.isEmpty || model.elsewhere {
            Rectangle().fill(look.color(.dividerStrokeColorDefault)).frame(height: 1).padding(.vertical, 4)
            if !found.isEmpty {
                Text(words("Zone_OtherComputers")).font(TextStyle.caption.font).foregroundStyle(look.color(.textFillColorSecondary))
                    .padding(EdgeInsets(top: 4, leading: 11, bottom: 4, trailing: 11)).accessibilityAddTraits(.isHeader)
            }
            ForEach(found, id: \.id) { other in
                row(.desktop, other.name) { model.pairing = PairAsk(preferred: other.id) }
                    .accessibilityLabel(words("Zone_ControlComputer", other.name))
            }
            if model.elsewhere { row(.home, words("Control_PlayHere")) { Task { await model.playHere() } } }
        }
    }

    private func row(_ icon: Icon, _ text: String, _ act: @escaping () -> Void) -> some View {
        Button {
            shown = false
            act()
        } label: {
            HStack(spacing: 12) {
                icon.text(size: 16).frame(width: 20).accessibilityHidden(true)
                Text(text).lineLimit(1)
                Spacer(minLength: 0)
            }
            .padding(EdgeInsets(top: 8, leading: 11, bottom: 9, trailing: 11))
        }
        .buttonStyle(SubtleButtonStyle())
    }

    private func foot(_ icon: Icon, _ key: String, enabled: Bool, _ act: @escaping () -> Void) -> some View {
        Button(action: act) {
            HStack(spacing: 12) {
                icon.text(size: 16).accessibilityHidden(true)
                Text(model.words(key)).lineLimit(1)
            }
            .foregroundStyle(look.color(enabled ? .textFillColorPrimary : .textFillColorDisabled))
            .padding(EdgeInsets(top: 8, leading: 11, bottom: 9, trailing: 11))
        }
        .buttonStyle(SubtleButtonStyle())
        .disabled(!enabled)
    }
}

private struct ZoneLine: View {
    let model: AppModel
    let zone: Server.ZoneSnapshot
    let zones: Zones
    let selected: Bool
    let close: @MainActor () -> Void
    @Environment(\.look) private var look
    @Environment(\.openSettings) private var openSettings
    @State private var hovered = false

    var body: some View {
        let words = model.words, name = zones.name(zone), detail = zones.detail(zone), connected = zones.output(of: zone)?.connected == true
        let tone: Paint = selected ? .accentTextFillColorPrimary : connected && zone.inUseBy.empty() ? .textFillColorPrimary : .textFillColorSecondary
        Button {
            close()
            model.select(zone: zone)
        } label: {
            HStack(spacing: 12) {
                zone.backend.icon.text(size: 16).frame(width: 20)
                VStack(alignment: .leading, spacing: 0) {
                    Text(name).lineLimit(1)
                    if !detail.isEmpty {
                        Text(detail).font(TextStyle.caption.font).lineLimit(1)
                            .foregroundStyle(look.color(selected ? .accentTextFillColorPrimary : .textFillColorSecondary))
                    }
                }
                Spacer(minLength: pauses ? 36 : 0)
            }
            .foregroundStyle(look.color(tone))
            .padding(EdgeInsets(top: 7, leading: 11, bottom: 7, trailing: 11))
        }
        .buttonStyle(SubtleButtonStyle(selected: selected))
        .disabled(!connected)
        .help(detail.isEmpty ? name : "\(name)\n\(detail)")
        .accessibilityLabel(words(selected ? "Zone_RowSelectedName" : "Zone_RowName", name, detail.isEmpty ? words("State_Stopped") : detail))
        // The button is there under the pointer alone.
        .accessibilityActions { if pauses { Button(words("Tip_Pause")) { model.pause(zone: String(zone.id)) } } }
        .overlay(alignment: .trailing) {
            // For a zone playing that the window does not follow.
            if pauses {
                Button { model.pause(zone: String(zone.id)) } label: { Icon.pause.text(size: 14) }
                    .buttonStyle(RoundButtonStyle(size: 32)).padding(.trailing, 4).opacity(hovered ? 1 : 0)
                    .help(words("Tip_Pause")).accessibilityLabel(words("Zone_PlayName", words("Tip_Pause"), name))
            }
        }
        .rightClickMenu { model.zoneMenu(zone, settings: { openSettings() }, close: close) }
        .onHover { hovered = $0 }
    }

    private var pauses: Bool { !selected && zone.playback.state == .Playing }
}

/// Which other outputs of its kind play with a zone, which keeps the queue.
struct GroupSheet: View {
    let model: AppModel
    let zone: String
    @State private var chosen: Set<String>?
    @Environment(\.dismiss) private var dismiss
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words
        if let shown = model.zone(zone) {
            let zones = Zones(model.shown, words), rows = Array(Bridge.groupRows(model.shown, shown))
            let checked = chosen ?? Set(rows.filter(\.checked).map { String($0.zone) })
            let name = zones.output(of: shown).map(zones.menuLabel) ?? String(shown.name)
            VStack(alignment: .leading, spacing: 12) {
                Text(words("Zone_GroupTitle", name)).font(TextStyle.subtitle.font).accessibilityAddTraits(.isHeader)
                Text(words(camel.isLocalOutput(shown.backend) ? "Zone_GroupLocalText" : "Zone_GroupText", name))
                    .fixedSize(horizontal: false, vertical: true)
                ScrollView {
                    VStack(alignment: .leading, spacing: 8) {
                        ForEach(rows, id: \.zone) { row in
                            let id = String(row.zone)
                            Toggle(text(row, zones), isOn: Binding { checked.contains(id) } set: { on in
                                chosen = on ? checked.union([id]) : checked.subtracting([id])
                            })
                            .disabled(!row.enabled)
                        }
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                }
                .frame(maxHeight: 300).fixedSize(horizontal: false, vertical: true)
                HStack(spacing: 8) {
                    Button(words("Zone_GroupSave")) { done(rows.map { String($0.zone) }.filter(checked.contains)) }
                        .buttonStyle(FilledButtonStyle(accent: true)).keyboardShortcut(.defaultAction)
                    if shown.playback.receivers.size() > 1 || shown.playback.members.size() > 1 {
                        Button(words("Zone_Ungroup")) { done([]) }.buttonStyle(FilledButtonStyle())
                    }
                    Button(words("Reset_Cancel")) { dismiss() }.buttonStyle(FilledButtonStyle()).keyboardShortcut(.cancelAction)
                }
                .frame(maxWidth: .infinity, alignment: .trailing)
            }
            .padding(24)
            .frame(width: 460)
            .font(TextStyle.body.font)
            .background(look.color(.solidBackgroundFillColorBase))
        }
    }

    private func done(_ others: [String]) {
        model.group(zone, with: others)
        dismiss()
    }

    private func text(_ row: ui.GroupRow, _ zones: Zones) -> String {
        let name = zones.menuText(row.row)
        if !row.heldBy.empty() { return model.words("Zone_ReceiverInUse", name, String(row.heldBy)) }
        return row.same ? model.words("Zone_SameDevice", name) : name
    }
}
