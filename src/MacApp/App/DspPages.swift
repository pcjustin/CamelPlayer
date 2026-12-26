// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI
import UniformTypeIdentifiers

private let nodes: [(node: camel.audio.DspNode, place: SettingsPlace)] = [(.Eq, .eq), (.Crossfeed, .crossfeed), (.Convolution, .convolution)]

extension SettingsPages {
    private var dspRow: Server.OutputRow? {
        let outputs = zones.outputs
        return outputs.first { EditedOutput($0) == state.dspOutput } ?? outputs.first(where: \.selected) ?? outputs.first
    }

    private var dspScope: OutputScope? { dspRow.map { OutputScope(model, EditedOutput($0)) } }

    private var gains: [(camel.ReplayGainMode, String)] {
        [(camel.ReplayGainMode.Off, "Off"), (.Track, "Track"), (.Album, "Album"), (.Auto, "Auto")]
            .map { ($0.0, words("Settings_ReplayGain\($0.1).Content")) }
    }

    private var crossfeeds: [(camel.CrossfeedPreset, String)] {
        [(.Default, words("Settings_CrossfeedDefault.Content")), (.ChuMoy, "Chu Moy"), (.JanMeier, "Jan Meier"),
         (.Custom, words("Settings_CrossfeedCustom.Content"))]
    }

    var dsp: SettingsPage {
        guard let scope = dspScope, let row = dspRow else { return SettingsPage(title: words("Output_Dsp"), groups: []) }
        let zones = zones, settings = scope.settings, gain = settings.replayGain
        let eq = [String(settings.eq.preset), words.counted("Dsp_Bands", settings.eq.bands.count)].filter { !$0.isEmpty }.joined(separator: " · ")
        let crossfeed = crossfeeds.first { $0.0 == settings.crossfeed.preset }?.1 ?? ""
        let file = String(settings.convolution.file)
        var first = SettingsRow(words("Settings_ReplayGain.Text"),
                                note: gain.mode == .Off ? "" : words("Dsp_Preamp", gain.preampDb.formatted(.number.precision(.fractionLength(0...1))))) {
            state.open(.replayGain)
        }
        .with { Choice(name: "\(words("Settings_ReplayGain.Text")), \(words("Settings_ReplayGainMode.Header"))", value: scope.bind(\.replayGain.mode), choices: gains) }
        first.dimmed = gain.mode == .Off
        let steps = Bridge.dspOrder(settings).map { node -> SettingsRow in
            let place = nodes.first { $0.node == node }?.place ?? .eq
            let (on, note, usable): (WritableKeyPath<Server.SettingsDto, Bool>, String, Bool) = switch node {
            case .Eq: (\.eq.enabled, eq, true)
            case .Crossfeed: (\.crossfeed.enabled, crossfeed, true)
            default: (\.convolution.enabled, file.isEmpty ? words("Convolution_NoFile") : file, !file.isEmpty)
            }
            var row = SettingsRow(words(node.key), note: note) { state.open(place) }
                .with { Toggle(words(node.key), isOn: scope.bind(on)).toggleStyle(.switch).labelsHidden().disabled(!usable) }
            (row.step, row.dimmed) = (node, !settings[keyPath: on])
            return row
        }
        let monoNote = words("Settings_MonoNote.Text"), stop = monoNote.contains("。") ? "。" : ". "
        var mono = SettingsRow(words("Dsp_NodeMono"), note: words("Settings_Mono.OnContent") + stop + monoNote, folds: true)
            .toggle(model.setting(\.mono) { $0.mono = $1 })
        mono.dimmed = !model.settings.mono
        let choices = zones.outputs.map { (EditedOutput($0), zones.menuLabel($0) + ($0.selected ? " (\(words("Output_InUse")))" : "")) }
        let chooser = SettingsRow(words("Dsp_OutputToSet")).pick(Binding { EditedOutput(row) } set: { state.dspOutput = $0 }, choices)
        let restore = Bridge.dspOrderIsDefault(settings) ? nil : AnyView(Button(words("Settings_DspRestoreOrder.Content")) {
            scope.change { $0 = Bridge.withDefaultDspOrder($0) }
        }
        .buttonStyle(FilledButtonStyle()))
        return SettingsPage(title: words("Output_Dsp"), owner: .controlled, groups: [
            SettingsGroup(rows: [chooser]),
            SettingsGroup(title: words("Dsp_ChainTitle"), rows: [first] + steps + [mono], note: words("Settings_DspOrderNote.Text"), chain: scope,
                          below: restore),
            SettingsGroup(rows: [SettingsRow(words("Dsp_Now"), note: state.summary)]),
            reset(words("Reset_Dsp"), words("Reset_DspNote"), question: words("Reset_DspQuestion", zones.menuLabel(row)), words("Reset_DspText")) {
                scope.change { $0 = Bridge.withoutDsp($0) }
            },
        ])
    }

    private func step(_ title: String, _ groups: (OutputScope) -> [SettingsGroup]) -> SettingsPage {
        SettingsPage(title: words(title), subtitle: dspRow.map { words("Dsp_MenuForOutput", zones.menuLabel($0)) } ?? "", owner: .controlled, up: .dsp,
                     groups: dspScope.map(groups) ?? [])
    }

    var replayGain: SettingsPage {
        step("Settings_ReplayGain.Text") { scope in
            let on = scope.settings.replayGain.mode != .Off
            var rows = [
                SettingsRow(words("Settings_ReplayGainMode.Header"), note: words("Settings_ReplayGainNote.Text"), folds: true)
                    .pick(scope.bind(\.replayGain.mode), gains),
                SettingsRow(words("Settings_ReplayGainPreamp.Header"), enabled: on).number(scope.bind(\.replayGain.preampDb), -15...15, step: 0.5),
                SettingsRow(words("Settings_ReplayGainNoValue.Header"), enabled: on)
                    .number(scope.bind(\.replayGain.noValuePreampDb), -15...15, step: 0.5),
                SettingsRow(words("Settings_ReplayGainClip.Header"), note: words("Settings_ReplayGainClip.OnContent"), enabled: on)
                    .toggle(scope.bind(\.replayGain.preventClipping)),
            ]
            let loudness = loudness(on)
            if !loudness.isEmpty { rows.append(SettingsRow(words("Settings_LoudnessAnalysis"), note: loudness)) }
            return [SettingsGroup(rows: rows)]
        }
    }

    private func loudness(_ on: Bool) -> String {
        let done = state.loudness
        func count(_ number: Int64) -> String { number.formatted(.number.locale(Locale(identifier: "en_US"))) }
        guard done.total > 0 else { return "" }
        var text = words("Loudness_Progress", count(done.analyzed), count(done.total))
        let space = text.hasSuffix("。") ? "" : " "
        if !on, done.analyzed < done.total { text += space + words("Loudness_Off") } else if done.running { text += space + words("Loudness_Analyzing") }
        return text
    }

    var eq: SettingsPage {
        step("Dsp_NodeEq") { scope in
            let eq = scope.settings.eq, presets = eq.presets.map { String($0.name) }, chosen = String(eq.preset), saved = presets.contains(chosen)
            let none = saved ? [] : [("", words("Settings_EqPreset.PlaceholderText"))]
            let more = ["Import", "Export", "DeletePreset", "Reset"].map { words("Settings_Eq\($0).Content") }.joined(separator: " ")
            return [SettingsGroup(rows: [
                SettingsRow(words("Settings_Eq.OnContent")).toggle(scope.bind(\.eq.enabled)),
                SettingsRow(words("Settings_EqPreset.Header"), words: more).with {
                    Choice(name: words("Settings_EqPreset.Header"), value: Binding { saved ? chosen : "" } set: { name in
                        guard let preset = eq.presets.first(where: { $0.name == std.string(name) }) else { return }
                        scope.change { ($0.eq.bands, $0.eq.preset) = (preset.bands, preset.name) }
                    }, choices: none + presets.map { ($0, $0) })
                    Button(words("Settings_EqSavePreset.Content")) { Task { await scope.saveEqPreset() } }.buttonStyle(FilledButtonStyle())
                    More(words: words, name: words("Settings_EqPreset.Header")) { [
                        MenuEntry(title: words("Settings_EqImport.Content")) { Task { await scope.importEq() } },
                        MenuEntry(title: words("Settings_EqExport.Content")) { scope.exportEq() },
                        MenuEntry(title: words("Settings_EqDeletePreset.Content"), enabled: saved) {
                            scope.change { s in
                                s.eq.presets = .init(s.eq.presets.filter { $0.name != s.eq.preset })
                                s.eq.preset = ""
                            }
                        },
                        MenuEntry(title: words("Settings_EqReset.Content")) {
                            scope.change { ($0.eq.bands, $0.eq.preset) = (camel.defaultEqBands(), "") }
                        },
                    ] }
                },
            ], note: words("Settings_EqNote.Text"), content: AnyView(EqEditor(scope: scope)))]
        }
    }

    var crossfeed: SettingsPage {
        step("Dsp_NodeCrossfeed") { scope in
            let own = scope.settings.crossfeed, custom = own.preset == .Custom, values = camel.crossfeedValues(own)
            return [SettingsGroup(rows: [
                SettingsRow(words("Settings_CrossfeedUse"), note: words("Settings_Crossfeed.OnContent")).toggle(scope.bind(\.crossfeed.enabled)),
                SettingsRow(words("Settings_CrossfeedPreset.Header")).pick(Binding { own.preset } set: { preset in
                    scope.change { s in
                        if preset == .Custom { (s.crossfeed.cutoffHz, s.crossfeed.feedDb) = (values.first, values.second) }
                        s.crossfeed.preset = preset
                    }
                }, crossfeeds),
                SettingsRow(words("Settings_CrossfeedCutoff.Header"), enabled: custom).number(Binding { Double(values.first) } set: { hz in
                    scope.change { $0.crossfeed.cutoffHz = UInt32(hz) }
                }, 300...2000),
                SettingsRow(words("Settings_CrossfeedFeed.Header"), note: words("Settings_CrossfeedFeedNote"), enabled: custom)
                    .number(Binding { values.second } set: { db in scope.change { $0.crossfeed.feedDb = db } }, 1...15, step: 0.1),
            ], note: words("Settings_CrossfeedNote.Text"))]
        }
    }

    var convolution: SettingsPage {
        step("Dsp_NodeConvolution") { scope in
            let file = String(scope.settings.convolution.file)
            let about = file.isEmpty ? words("Convolution_NoFile") : [file, state.impulse].filter { !$0.isEmpty }.joined(separator: "\n")
            return [SettingsGroup(rows: [
                SettingsRow(words("Settings_Convolution.OnContent"), enabled: !file.isEmpty).toggle(scope.bind(\.convolution.enabled)),
                SettingsRow(words("Settings_ConvolutionFile"), note: about).with {
                    Button(words("Settings_ConvolutionChoose.Content")) { Task { await chooseImpulse(scope) } }.buttonStyle(FilledButtonStyle())
                    Button(words("Settings_ConvolutionRemove.Content")) { scope.change { $0.convolution = .init() } }
                        .buttonStyle(FilledButtonStyle()).disabled(file.isEmpty)
                },
            ], note: words("Settings_ConvolutionNote.Text"))]
        }
    }

    private func chooseImpulse(_ scope: OutputScope) async {
        let panel = NSOpenPanel()
        panel.allowedContentTypes = [.wav, .zip]
        guard panel.runModal() == .OK, let file = panel.url?.path(percentEncoded: false), let link = model.link else { return }
        state.impulse = words("Convolution_Loading")
        do {
            let kept = try await link.read { bridge, _ in bridge.keepFile(std.string(file)) } ?? file
            if kept == String(scope.settings.convolution.file) { await readImpulse(scope) }
            scope.change { ($0.convolution.file, $0.convolution.enabled) = (std.string(kept), true) }
        } catch { state.impulse = words("Convolution_NotSent") }
    }

    private func readImpulse(_ scope: OutputScope) async {
        let rate = scope.rate, file = scope.settings.convolution.file
        guard !file.empty(), let link = model.link else { return state.impulse = "" }
        if state.impulse.isEmpty { state.impulse = words("Convolution_Loading") }
        let about = try? await link.read { bridge, _ in bridge.impulse(file, rate) }
        if !Task.isCancelled { state.impulse = about.map { words.impulse($0, rate) } ?? words("Convolution_Unreadable") }
    }

    func hear() async {
        if state.place == .about { return await state.measure() }
        guard let scope = dspScope else { return }
        if state.place == .convolution { return await readImpulse(scope) }
        guard state.place == .dsp, let found = await model.link?.dspSummary(Handed(value: scope.settings), scope.rate).value else { return }
        if !Task.isCancelled { state.summary = words(String(found.key), String(format: "%.1f", found.attenuationDb)) }
    }
}

struct DspChain: View {
    let scope: OutputScope
    let state: SettingsState
    let rows: [SettingsRow]
    @State private var order: [camel.audio.DspNode]?
    @State private var held: (node: camel.audio.DspNode, from: CGFloat, y: CGFloat)?
    @State private var frames: [camel.audio.DspNode: CGRect] = [:]
    @Environment(\.look) private var look

    var body: some View {
        let words = scope.model.words, kept = rows.compactMap(\.step), shown = order ?? kept
        let steps = shown.compactMap { node in rows.first { $0.step == node } }
        VStack(spacing: 0) {
            ForEach(Array((rows.prefix(1) + steps + rows.suffix(1)).enumerated()), id: \.element.id) { index, row in
                if index > 0 { RowDivider() }
                let line = HStack(spacing: 0) {
                    if let node = row.step { grip(node, row.title, shown) } else { Color.clear.frame(width: 28, height: 1) }
                    SettingsRowView(row: row, words: words, state: state)
                }
                .padding(.leading, 6)
                if let node = row.step {
                    let lifted = held?.node == node
                    line.background(look.color(lifted ? .solidBackgroundFillColorBase : .subtleFillColorTransparent))
                        .shadow(color: .black.opacity(lifted ? 0.25 : 0), radius: 6)
                        .offset(y: lifted ? offset(node) : 0)
                        .onGeometryChange(for: CGRect.self) { $0.frame(in: .named(Self.space)) } action: { frames[node] = $0 }
                        .zIndex(lifted ? 1 : 0)
                        .rightClickMenu { moves(node, shown) }
                } else { line }
            }
        }
        .coordinateSpace(.named(Self.space))
    }

    private nonisolated static let space = "DspChain"

    private func offset(_ node: camel.audio.DspNode) -> CGFloat {
        guard let held, let frame = frames[node] else { return 0 }
        return held.y - held.from - frame.minY
    }

    private func moves(_ node: camel.audio.DspNode, _ shown: [camel.audio.DspNode]) -> [MenuEntry] {
        let words = scope.model.words
        return [MenuEntry(title: words("Dsp_MoveUp"), icon: .chevronUp, enabled: shown.first != node) { move(node, down: false) },
                MenuEntry(title: words("Dsp_MoveDown"), icon: .chevronDown, enabled: shown.last != node) { move(node, down: true) }]
    }

    private func move(_ node: camel.audio.DspNode, down: Bool) { scope.change { $0 = Bridge.withDspMoved($0, node, down) } }

    private func grip(_ node: camel.audio.DspNode, _ name: String, _ shown: [camel.audio.DspNode]) -> some View {
        let words = scope.model.words
        return MenuButton(style: SubtleButtonStyle(), entries: { moves(node, shown) }) {
            Icon.reOrderDotsVertical.text(size: 16).foregroundStyle(look.color(.textFillColorSecondary)).frame(width: 28, height: 32)
        }
        .help(words("Dsp_Move", name)).accessibilityLabel(words("Dsp_Move", name))
        .onKeyPress(.upArrow) { move(node, down: false); return .handled }
        .onKeyPress(.downArrow) { move(node, down: true); return .handled }
        .highPriorityGesture(DragGesture(minimumDistance: 4, coordinateSpace: .named(Self.space)).onChanged { drag in
            guard let frame = frames[node] else { return }
            if held == nil { (held, order) = ((node, drag.startLocation.y - frame.minY, drag.location.y), shown) }
            held?.y = drag.location.y
            guard var now = order, let at = now.firstIndex(of: node) else { return }
            if at > 0, let above = frames[now[at - 1]], drag.location.y < above.midY { now.swapAt(at, at - 1) }
            else if at + 1 < now.count, let below = frames[now[at + 1]], drag.location.y > below.midY { now.swapAt(at, at + 1) }
            if now != order { order = now }
        }.onEnded { _ in
            let from = rows.compactMap(\.step).firstIndex(of: node), to = order?.firstIndex(of: node)
            (held, order) = (nil, nil)
            guard let from, let to, from != to else { return }
            scope.change { settings in
                for _ in 0..<abs(to - from) { settings = Bridge.withDspMoved(settings, node, to > from) }
            }
        })
    }
}

extension Words {
    func impulse(_ about: Bridge.ImpulseAbout, _ rate: UInt32) -> String {
        guard about.problem.empty() else { return self(String(about.problem)) }
        func kilohertz(_ rate: UInt32) -> String { String(format: "%g", Double(rate) / 1000) }
        let layout = about.channels == 1 ? "Convolution_Mono" : about.channels == 2 ? "Convolution_Stereo" : "Convolution_TrueStereo"
        return ([self("Convolution_Info", self(layout), "\(about.frames)", String(format: "%.2f", Double(about.frames) / Double(rate)), kilohertz(rate)),
                 self("Convolution_Rates", about.rates.map(kilohertz).joined(separator: ", "))]
            + (about.convertedFrom > 0 ? [self("Convolution_Converted", kilohertz(about.convertedFrom))] : [])).joined(separator: " ")
    }
}

extension camel.audio.DspNode {
    var key: String {
        switch self {
        case .Eq: "Dsp_NodeEq"
        case .Crossfeed: "Dsp_NodeCrossfeed"
        case .Convolution: "Dsp_NodeConvolution"
        default: "Dsp_NodeMono"
        }
    }
}
