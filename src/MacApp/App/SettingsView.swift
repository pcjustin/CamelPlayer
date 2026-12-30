// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import ServiceManagement
import SwiftUI

enum SettingsPlace: Hashable {
    case library, outputs, output(EditedOutput), playback, dsp, replayGain, eq, crossfeed, convolution, interface, hotkeys, connections, about

    static let categories: [SettingsPlace] = [.library, .outputs, .playback, .dsp, .interface, .connections, .about]

    var category: SettingsPlace {
        switch self {
        case .output: .outputs
        case .replayGain, .eq, .crossfeed, .convolution: .dsp
        case .hotkeys: .interface
        default: self
        }
    }

    var icon: Icon {
        switch category {
        case .library: .library
        case .outputs: .speakerBox
        case .playback: .play
        case .dsp: .headphones
        case .interface: .paintBrush
        case .connections: .desktop
        default: .info
        }
    }

    var title: String {
        switch self {
        case .library: "Settings_Library.Text"
        case .outputs, .output: "Settings_Outputs.Text"
        case .playback: "Settings_Playback.Text"
        case .dsp: "Output_Dsp"
        case .replayGain: "Settings_ReplayGain.Text"
        case .eq: "Dsp_NodeEq"
        case .crossfeed: "Dsp_NodeCrossfeed"
        case .convolution: "Dsp_NodeConvolution"
        case .interface: "Settings_Interface.Text"
        case .hotkeys: "Settings_Hotkeys.Text"
        case .connections: "Settings_Connections"
        case .about: "Settings_AboutMaintenance"
        }
    }
}

enum SettingsOwner { case this, controlled }

@MainActor
struct SettingsRow: @MainActor Identifiable {
    var id: String
    let title: String
    var note = ""
    var folds = false
    var words = ""
    var enabled = true
    var dimmed = false
    var named = false
    var go: (@MainActor () -> Void)?
    var step: camel.audio.DspNode?
    var control: AnyView?

    init(_ title: String, id: String? = nil, note: String = "", folds: Bool = false, words: String = "", enabled: Bool = true,
         go: (@MainActor () -> Void)? = nil) {
        (self.id, self.title, self.note, self.folds) = (id ?? title, title, note, folds)
        (self.words, self.enabled, self.go) = (words, enabled, go)
    }

    func with(named: Bool = false, @ViewBuilder _ control: () -> some View) -> SettingsRow {
        var row = self
        (row.control, row.named) = (AnyView(control()), named)
        return row
    }

    func toggle(_ on: Binding<Bool>) -> SettingsRow {
        with(named: true) { Toggle(title, isOn: on).toggleStyle(.switch).labelsHidden() }
    }

    func pick<Value: Hashable>(_ value: Binding<Value>, _ choices: [(Value, String)]) -> SettingsRow {
        var row = with(named: true) { Choice(name: title, value: value, choices: choices) }
        row.words = ([words] + choices.map(\.1)).joined(separator: " ")
        return row
    }

    func number(_ value: Binding<Double>, _ range: ClosedRange<Double>, step: Double = 1) -> SettingsRow {
        with(named: true) { NumberField(name: title, value: value, range: range, step: step) }
    }

    func button(_ label: String, _ act: @escaping @MainActor () -> Void) -> SettingsRow {
        with { Button(label, action: act).buttonStyle(FilledButtonStyle()).accessibilityLabel(label == title ? label : "\(label), \(title)") }
    }

    func text(_ value: String) -> SettingsRow {
        with { Text(value).textSelection(.enabled).fixedSize(horizontal: false, vertical: true) }
    }

    func matches(_ query: String, in group: String) -> Bool {
        [title, note, words, group].contains { Self.holds($0, query) }
    }

    func rank(_ query: String) -> Int { Self.holds(title, query, atStart: true) ? 0 : Self.holds(title, query) ? 1 : 2 }

    private static func holds(_ text: String, _ query: String, atStart: Bool = false) -> Bool {
        let options: String.CompareOptions = [.caseInsensitive, .diacriticInsensitive, .widthInsensitive]
        return text.range(of: query, options: atStart ? options.union(.anchored) : options) != nil
    }
}

@MainActor
struct SettingsGroup {
    var title = ""
    var owner: SettingsOwner?
    var rows: [SettingsRow] = []
    var note = ""
    var folds = false
    var chain: OutputScope?
    var content: AnyView?
    var below: AnyView?
}

@MainActor
struct SettingsPage {
    let title: String
    var subtitle = ""
    var owner: SettingsOwner?
    var up: SettingsPlace?
    var top: AnyView?
    var groups: [SettingsGroup]
}

@MainActor
struct SettingsHit: @MainActor Identifiable {
    let id: Int
    let place: SettingsPlace
    let trail: String
    let row: SettingsRow
    let folded: Bool

    static func find(_ query: String, in pages: [(place: SettingsPlace, trail: String, page: SettingsPage)]) -> [SettingsHit] {
        var found: [SettingsHit] = [], seen: Set<String> = []
        for (place, trail, page) in pages {
            for group in page.groups {
                for row in group.rows where row.matches(query, in: group.title) {
                    let scope: String = if case .output = place { "output" } else { trail }
                    guard seen.insert("\(scope)\n\(row.id)").inserted else { continue }
                    found.append(SettingsHit(id: found.count, place: place, trail: trail, row: row, folded: group.folds))
                }
            }
        }
        let ranks = (0...2).map { rank in found.filter { $0.row.rank(query) == rank } }
        return Array(ranks.joined().prefix(40))
    }
}

struct SettingsView: View {
    let model: AppModel
    @State private var state = SettingsState()

    var body: some View {
        let look = model.look
        HStack(spacing: 0) {
            SettingsSidebar(model: model, state: state)
            Rectangle().fill(look.color(.dividerStrokeColorDefault)).frame(width: 1)
            ZStack(alignment: .topLeading) {
                if model.opening == .open {
                    if state.query.trimmed.isEmpty { SettingsPageView(model: model, state: state) } else { SettingsFound(model: model, state: state) }
                }
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        }
        .frame(minWidth: 680, idealWidth: 960, maxWidth: .infinity, minHeight: 420, idealHeight: 760, maxHeight: .infinity)
        .background(look.color(.solidBackgroundFillColorBase))
        .font(TextStyle.body.font)
        .foregroundStyle(look.color(.textFillColorPrimary))
        .tint(look.color(.accentFillColorDefault))
        .environment(\.look, look)
        .navigationTitle(model.words("Settings_Title.Text"))
        .focusedSceneValue(state)
        .sheet(item: $state.pairing) { PairingSheet(model: model, pairing: $0).environment(\.look, look) }
        .sheet(isPresented: $state.adding) { HQPlayerSheet(model: model).environment(\.look, look) }
        .pairs(model, $state.computer)
        .onChange(of: model.settingsAsked, initial: true) {
            guard let asked = model.settingsAsked else { return }
            model.settingsAsked = nil
            if asked == .dsp { state.dspOutput = nil }
            state.open(asked)
        }
        .onChange(of: model.settings.startWithWindowsAsked) { state.readLogin() }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in state.readLogin() }
        .task(id: model.opening) { await state.follow(model) }
        .task(id: Controlled(opening: model.opening, allowed: model.settings.allowControl, name: String(model.settings.ownName))) { await state.followDevices(model) }
        .task(id: state.place) { if state.place == .outputs { await model.askSameNames() } }
    }

    private struct Controlled: Equatable { let opening: AppModel.Opening, allowed: Bool, name: String }
}

private struct SettingsSidebar: View {
    let model: AppModel
    @Bindable var state: SettingsState
    @FocusState private var typing: Bool
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words, searching = !state.query.trimmed.isEmpty
        VStack(spacing: 4) {
            TextField(words("Settings_Search"), text: $state.query, prompt: Text(words("Settings_Search")))
                .textFieldStyle(.roundedBorder).accessibilityLabel(words("Settings_Search"))
                .focused($typing)
                .onChange(of: state.searchAsked) { typing = true }
                .onSubmit { if searching { state.entered += 1 } }
                .onExitCommand { state.query = "" }
                .padding(EdgeInsets(top: 0, leading: 4, bottom: 8, trailing: 4))
            ForEach(SettingsPlace.categories, id: \.self) { place in
                let here = !searching && state.place.category == place
                Button { state.open(place) } label: {
                    HStack(spacing: 4) {
                        place.icon.text(size: 18).frame(width: 40).accessibilityHidden(true)
                        Text(words(place.title)).fontWeight(here ? .semibold : .regular).lineLimit(1)
                        Spacer(minLength: 0)
                    }
                    .frame(maxWidth: .infinity, minHeight: 36, alignment: .leading)
                    .overlay(alignment: .leading) {
                        if here { Capsule().fill(look.color(.accentFillColorDefault)).frame(width: 3, height: 16) }
                    }
                }
                .buttonStyle(SubtleButtonStyle(selected: here))
                .accessibilityAddTraits(here ? .isSelected : [])
            }
            Spacer(minLength: 0)
        }
        .padding(EdgeInsets(top: 12, leading: 8, bottom: 12, trailing: 8))
        .frame(width: 236)
        .accessibilityElement(children: .contain)
        .accessibilityLabel(words("Settings_Title.Text"))
    }
}

private struct SettingsPageView: View {
    let model: AppModel
    let state: SettingsState
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words, page = SettingsPages(model: model, state: state).page(state.place)
        ScrollViewReader { reader in
            ScrollView {
                VStack(alignment: .leading, spacing: 20) {
                    VStack(alignment: .leading, spacing: 4) {
                        if let up = page.up {
                            Button { state.goBack() } label: {
                                HStack(spacing: 6) {
                                    Icon.chevronLeft.text(size: 12).accessibilityHidden(true)
                                    Text(words(up.title))
                                }
                                .foregroundStyle(look.color(.accentTextFillColorPrimary)).padding(.horizontal, 8).frame(height: 28)
                            }
                            .buttonStyle(SubtleButtonStyle()).padding(.leading, -8)
                            .modifier(TakesFocus(name: SettingsState.backLink, state: state))
                        }
                        HStack(spacing: 10) {
                            Text(page.title).font(TextStyle.title.font).accessibilityAddTraits(.isHeader)
                            Badge(model: model, owner: page.owner)
                        }
                        if !page.subtitle.isEmpty { Note(page.subtitle) }
                    }
                    page.top
                    ForEach(Array(page.groups.enumerated()), id: \.offset) { _, group in
                        SettingsCard(model: model, state: state, group: group)
                    }
                }
                .frame(maxWidth: 760, alignment: .leading)
                .padding(EdgeInsets(top: 20, leading: 24, bottom: 32, trailing: 24))
                .frame(maxWidth: .infinity, alignment: .leading)
            }
            .id(state.place)
            .task(id: state.hit) {
                guard !state.hit.isEmpty else { return }
                try? await Task.sleep(for: .milliseconds(50))
                reader.scrollTo(state.hit, anchor: .center)
                try? await Task.sleep(for: .milliseconds(2400))
                if !Task.isCancelled { state.hit = "" }
            }
        }
        .task(id: Heard(place: state.place, output: state.dspOutput, settings: model.settings)) {
            await SettingsPages(model: model, state: state).hear()
        }
    }

    private struct Heard: Equatable {
        let place: SettingsPlace, output: EditedOutput?, settings: Server.SettingsDto
        static func == (a: Heard, b: Heard) -> Bool { a.place == b.place && a.output == b.output && a.settings == b.settings }
    }
}

private struct SettingsFound: View {
    let model: AppModel
    let state: SettingsState
    @FocusState private var focused: Int?
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words, query = state.query.trimmed
        let found = SettingsHit.find(query, in: SettingsPages(model: model, state: state).every)
        ScrollView {
            VStack(alignment: .leading, spacing: 12) {
                Text(words("Settings_SearchFor", query)).font(TextStyle.title.font).accessibilityAddTraits(.isHeader)
                if found.isEmpty { Note(words("Settings_SearchNone")) } else {
                    VStack(spacing: 0) {
                        ForEach(Array(found.enumerated()), id: \.element.id) { index, hit in
                            if index > 0 { Rectangle().fill(look.color(.dividerStrokeColorDefault)).frame(height: 1) }
                            Button { state.open(hit) } label: {
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(hit.row.title)
                                    Text(hit.trail).font(TextStyle.caption.font).foregroundStyle(look.color(.textFillColorSecondary))
                                }
                                .frame(maxWidth: .infinity, alignment: .leading)
                                .padding(EdgeInsets(top: 8, leading: 16, bottom: 8, trailing: 16))
                            }
                            .buttonStyle(SubtleButtonStyle())
                            .focusable()
                            .focused($focused, equals: index)
                            .onKeyPress(keys: [.return, .space]) { _ in state.open(hit); return .handled }
                            .onKeyPress(.downArrow) { focused = min(index + 1, found.count - 1); return .handled }
                            .onKeyPress(.upArrow) { focused = max(index - 1, 0); return .handled }
                        }
                    }
                    .card(look)
                }
            }
            .frame(maxWidth: 760, alignment: .leading)
            .padding(EdgeInsets(top: 20, leading: 24, bottom: 32, trailing: 24))
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .onChange(of: state.entered) { focused = found.isEmpty ? nil : 0 }
        .onChange(of: found.isEmpty, initial: true) { if found.isEmpty { announce(words("Settings_SearchNone")) } }
    }
}

extension View {
    fileprivate func card(_ look: Look) -> some View {
        let shape = RoundedRectangle(cornerRadius: MainWindowSize.SettingsCardStyle.cornerRadius)
        return background(look.color(.cardBackgroundFillColorDefault), in: shape)
            .overlay { shape.strokeBorder(look.color(.cardStrokeColorDefault)).allowsHitTesting(false) }
    }
}

private struct Badge: View {
    let model: AppModel
    let owner: SettingsOwner?
    @Environment(\.look) private var look

    var body: some View {
        if model.elsewhere, let owner {
            let there = owner == .controlled
            Text(there ? String(model.settings.controlled.name) : model.words("Settings_ThisComputer")).font(TextStyle.caption.font)
                .foregroundStyle(look.color(there ? .accentTextFillColorPrimary : .textFillColorSecondary)).lineLimit(1)
                .padding(.horizontal, 8).padding(.vertical, 1)
                .overlay { Capsule().strokeBorder(look.color(there ? .accentFillColorDefault : .controlStrongStrokeColorDefault)) }
        }
    }
}

private struct SettingsCard: View {
    let model: AppModel
    let state: SettingsState
    let group: SettingsGroup
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words, folded = group.folds && !state.advanced
        VStack(alignment: .leading, spacing: 8) {
            if !group.title.isEmpty || model.elsewhere && group.owner != nil {
                HStack(spacing: 10) {
                    if group.folds {
                        Button { state.advanced.toggle() } label: {
                            HStack(spacing: 6) {
                                (folded ? Icon.chevronRight : .chevronDown).text(size: 12).accessibilityHidden(true)
                                Text(group.title).font(TextStyle.bodyStrong.font)
                            }
                            .padding(.horizontal, 8).frame(height: 28)
                        }
                        .buttonStyle(SubtleButtonStyle()).padding(.leading, -8)
                        .accessibilityAddTraits(folded ? [] : .isSelected)
                    } else if !group.title.isEmpty {
                        Text(group.title).font(TextStyle.bodyStrong.font).accessibilityAddTraits(.isHeader)
                    }
                    Badge(model: model, owner: group.owner)
                }
            }
            if folded { Note(words("Output_AdvancedNote")) } else {
                VStack(spacing: 0) {
                    if let chain = group.chain { DspChain(scope: chain, state: state, rows: group.rows) } else {
                        ForEach(Array(group.rows.enumerated()), id: \.element.id) { index, row in
                            if index > 0 { RowDivider() }
                            SettingsRowView(row: row, words: words, state: state)
                        }
                    }
                    group.content
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .card(look)
                if !group.note.isEmpty { Note(group.note, folded: words) }
                group.below
            }
        }
    }
}

struct RowDivider: View {
    @Environment(\.look) private var look
    var body: some View { Rectangle().fill(look.color(.dividerStrokeColorDefault)).frame(height: 1) }
}

struct SettingsRowView: View {
    let row: SettingsRow
    let words: Words
    let state: SettingsState
    @State private var hovered = false
    @Environment(\.look) private var look

    var body: some View {
        RowLayout {
            VStack(alignment: .leading, spacing: 2) {
                if row.go != nil {
                    Button { state.enter(row) } label: { Text(row.title).frame(maxWidth: .infinity, alignment: .leading).contentShape(Rectangle()) }
                        .buttonStyle(.plain)
                        .modifier(TakesFocus(name: row.id, state: state))
                } else { Text(row.title).fixedSize(horizontal: false, vertical: true).accessibilityHidden(row.named) }
                if !row.note.isEmpty { Note(row.note, folded: row.folds ? words : nil).font(TextStyle.caption.font) }
            }
            .opacity(row.enabled && !row.dimmed ? 1 : 0.5)
            HStack(spacing: 8) {
                row.control.disabled(!row.enabled).modifier(TakesFocus(name: row.go == nil ? row.id : "", state: state))
                if row.go != nil {
                    Icon.chevronRight.text(size: 14).foregroundStyle(look.color(.textFillColorSecondary)).accessibilityHidden(true)
                }
            }
        }
        .padding(EdgeInsets(top: 8, leading: 16, bottom: 8, trailing: 16))
        .frame(minHeight: 48)
        .background {
            Rectangle().fill(look.color(.accentFillColorDefault)).opacity(state.hit == row.id ? 0.25 : 0)
            if row.go != nil, hovered { Rectangle().fill(look.color(.subtleFillColorSecondary)) }
        }
        .contentShape(Rectangle())
        .onHover { hovered = $0 }
        .gesture(TapGesture().onEnded { state.enter(row) }, isEnabled: row.go != nil)
        .id(row.id)
    }
}

private struct TakesFocus: ViewModifier {
    let name: String
    let state: SettingsState
    @FocusState private var focused: Bool

    func body(content: Content) -> some View {
        content.focused($focused).onAppear {
            guard !name.isEmpty, state.focus == name else { return }
            state.focus = ""
            DispatchQueue.main.async { focused = true }
        }
    }
}

private struct RowLayout: Layout {
    private let gap: CGFloat = 16, least: CGFloat = 200

    private func measure(_ subviews: Subviews, _ width: CGFloat) -> (text: CGSize, control: CGSize, beside: Bool) {
        let ideal = subviews[1].sizeThatFits(.unspecified)
        let beside = ideal.width + gap + least <= width
        let room = beside ? width - (ideal.width > 0 ? ideal.width + gap : 0) : width
        return (subviews[0].sizeThatFits(.init(width: room, height: nil)),
                beside ? ideal : subviews[1].sizeThatFits(.init(width: width, height: nil)), beside)
    }

    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        let width = proposal.width.map { $0.isFinite ? $0 : 760 } ?? 760, parts = measure(subviews, width)
        return CGSize(width: width, height: parts.beside ? max(parts.text.height, parts.control.height) : parts.text.height + 8 + parts.control.height)
    }

    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        let parts = measure(subviews, bounds.width)
        if parts.beside {
            let room = bounds.width - (parts.control.width > 0 ? parts.control.width + gap : 0)
            subviews[0].place(at: CGPoint(x: bounds.minX, y: bounds.midY), anchor: .leading, proposal: .init(width: room, height: nil))
            subviews[1].place(at: CGPoint(x: bounds.maxX, y: bounds.midY), anchor: .trailing, proposal: .init(parts.control))
        } else {
            subviews[0].place(at: bounds.origin, proposal: .init(width: bounds.width, height: nil))
            subviews[1].place(at: CGPoint(x: bounds.minX, y: bounds.minY + parts.text.height + 8), proposal: .init(parts.control))
        }
    }
}

@MainActor
@Observable
final class SettingsState {
    private(set) var place = SettingsPlace.library
    var query = ""
    var entered = 0
    var hit = ""
    var advanced = false
    var dspOutput: EditedOutput?
    var pairing: Pairing?
    var adding = false
    var computer: PairAsk?
    var refresh: (id: UInt64, run: UInt64)?
    var reach: String?
    var devices: [Bridge.PairedDevice]?
    var codeRequired = true
    var nameSaid = ""
    var updating = false
    var summary = ""
    var impulse = ""
    var sizes = Bridge.DataSizes()
    var paths = false
    var collecting = false
    var collected: (done: Bool, file: String)?
    private(set) var login = SMAppService.mainApp.status
    private(set) var loginFailed = false
    private(set) var scan = Server.LibraryScanProgress()
    private(set) var loudness = Server.LoudnessProgress()
    private(set) var files = Server.FileCheckProgress()
    private(set) var problems: [Server.FileProblem] = []
    private(set) var discord = Server.DiscordStatus()
    var listenBrainz = Server.ListenBrainzStatus()
    var listenBrainzSaid = ""

    static let backLink = "back"
    var searchAsked = 0
    @ObservationIgnored var focus = ""
    @ObservationIgnored private var entry = ""
    var canGoBack: Bool { place.category != place }

    private var byKey: Bool { [.keyDown, .keyUp].contains(NSApplication.shared.currentEvent?.type) }

    func open(_ place: SettingsPlace) { (self.place, query, hit, focus) = (place, "", "", "") }

    func enter(_ row: SettingsRow) {
        let keyed = byKey
        entry = row.id
        row.go?()
        if keyed { focus = Self.backLink }
    }

    func goBack() {
        let keyed = byKey
        open(place.category)
        if keyed { focus = entry }
    }

    func open(_ found: SettingsHit) {
        open(found.place)
        if found.folded { advanced = true }
        hit = found.row.id
        if found.place != .hotkeys { focus = found.row.id }
        announce(found.row.title)
    }

    func readLogin() { login = SMAppService.mainApp.status }

    func openAtLogin(_ on: Bool) {
        let app = SMAppService.mainApp
        do { try on ? app.register() : app.unregister() } catch { Bridge.logLine(std.string("login item: \(error)")) }
        login = app.status
        loginFailed = on != (login == .enabled) && login != .requiresApproval
    }

    func follow(_ model: AppModel) async {
        while !Task.isCancelled, model.opening == .open, model.link != nil {
            await read(model)
            try? await Task.sleep(for: .seconds(1))
        }
    }

    func read(_ model: AppModel) async {
        guard let link = model.link else { return }
        if let scan = try? await link.read({ bridge, _ in bridge.scanProgress() }) {
            if scan.scans != self.scan.scans { await model.readRoots() }
            self.scan = scan
        }
        if let loudness = try? await link.read({ bridge, _ in bridge.loudnessProgress() }) { self.loudness = loudness }
        if let files = try? await link.read({ bridge, _ in bridge.fileCheck() }) {
            let before = self.files
            self.files = files
            if (files.problems, files.completed, files.running) != (before.problems, before.completed, before.running),
               let found = try? await link.read({ bridge, _ in bridge.fileProblems() }) {
                problems = found
            }
        }
        discord = link.discord
        if link.serves("listenBrainz"), let told = try? await link.read({ bridge, _ in bridge.listenBrainz() }) { listenBrainz = told }
    }
}

struct Flow: Layout {
    var spacing: CGFloat = 0

    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        let places = places(subviews, within: proposal.width ?? .infinity)
        return CGSize(width: places.map(\.maxX).max() ?? 0, height: places.map(\.maxY).max() ?? 0)
    }

    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        for (view, place) in zip(subviews, places(subviews, within: bounds.width)) {
            view.place(at: CGPoint(x: bounds.minX + place.minX, y: bounds.minY + place.minY), proposal: .init(place.size))
        }
    }

    private func places(_ subviews: Subviews, within width: CGFloat) -> [CGRect] {
        var at = CGPoint.zero, line: CGFloat = 0
        return subviews.map { view in
            let size = view.sizeThatFits(.unspecified)
            if at.x > 0, at.x + size.width > width { (at, line) = (CGPoint(x: 0, y: at.y + line + spacing), 0) }
            defer { (at.x, line) = (at.x + size.width + spacing, max(line, size.height)) }
            return CGRect(origin: at, size: size)
        }
    }
}

struct Labelled<Control: View>: View {
    let name: String
    @ViewBuilder let control: Control

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(name).accessibilityHidden(true)
            control.labelsHidden()
        }
    }
}

struct Choice<Value: Hashable>: View {
    let name: String
    @Binding var value: Value
    let choices: [(Value, String)]

    var body: some View {
        Picker(name, selection: $value) {
            ForEach(choices, id: \.0) { Text($0.1).tag($0.0) }
        }
        .labelsHidden().textTint()
    }
}

extension View {
    func textTint() -> some View { modifier(TextTint()) }
}

private struct TextTint: ViewModifier {
    @Environment(\.look) private var look

    func body(content: Content) -> some View { content.tint(look.color(.textFillColorPrimary)) }
}

struct NumberField: View {
    let name: String
    @Binding var value: Double
    let range: ClosedRange<Double>
    var step = 1.0

    var body: some View {
        let kept = Binding { value } set: { typed in
            let next = min(max((typed / step).rounded() * step, range.lowerBound), range.upperBound)
            if next != value { value = next }
        }
        HStack(spacing: 4) {
            TextField(name, value: kept, format: .number.grouping(.never)).textFieldStyle(.roundedBorder).frame(width: 90)
                .accessibilityLabel(name)
            Stepper(name, value: kept, in: range, step: step)
        }
        .labelsHidden()
    }
}

struct Note: View {
    let text: String
    let words: Words?
    @State private var whole = false
    @Environment(\.look) private var look

    init(_ text: String, folded words: Words? = nil) { (self.text, self.words) = (text, words) }

    var body: some View {
        let first = words.flatMap { _ in Self.firstSentence(text) }
        let shown = whole || first == nil ? text : first!
        VStack(alignment: .leading, spacing: 2) {
            Text(shown).fixedSize(horizontal: false, vertical: true).foregroundStyle(look.color(.textFillColorSecondary))
            if let words, first != nil {
                Button(words(whole ? "Settings_LessInfo" : "Settings_MoreInfo")) { whole.toggle() }
                    .buttonStyle(.plain).foregroundStyle(look.color(.accentTextFillColorPrimary))
            }
        }
    }

    static func firstSentence(_ text: String) -> String? {
        guard let end = [text.range(of: "。"), text.range(of: ". ")].compactMap({ $0 }).min(by: { $0.lowerBound < $1.lowerBound })
        else { return nil }
        let first = text[..<end.upperBound].trimmingCharacters(in: .whitespaces)
        return end.upperBound == text.endIndex ? nil : first
    }
}

extension AppModel {
    func setting<Value>(_ read: @escaping (Server.SettingsDto) -> Value,
                        _ write: @escaping (inout Server.SettingsDto, Value) -> Void) -> Binding<Value> {
        Binding { read(self.settings) } set: { value in self.change { write(&$0, value) } }
    }
}

enum CamelPlayerWindow { static let id = "main" }
