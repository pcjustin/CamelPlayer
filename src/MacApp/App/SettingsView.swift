// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI

/// The settings window's cards, in the Windows page's order.
enum SettingsSection: String, CaseIterable {
    case library, outputs, playback, volume, crossfade, dsp, status, interface, hotkeys, computers, reset, about

    /// The links over the cards; the one for DSP opens the three cards from the volume's on.
    static let linked: [SettingsSection] = [.library, .outputs, .playback, .volume, .status, .interface, .hotkeys, .computers, .reset, .about]

    var icon: Icon {
        switch self {
        case .library: .library
        case .outputs: .speakerBox
        case .playback: .play
        case .volume: .speaker2
        case .crossfade: .musicNote2
        case .dsp: .headphones
        case .status: .pulse
        case .interface: .paintBrush
        case .hotkeys: .keyboard
        case .computers: .desktop
        case .reset: .arrowClockwise
        case .about: .info
        }
    }

    var title: String {
        switch self {
        case .library: "Settings_Library.Text"
        case .outputs: "Settings_Outputs.Text"
        case .playback: "Settings_Playback.Text"
        case .volume: "Settings_VolumeCard.Text"
        case .crossfade: "Settings_Crossfade.Text"
        case .dsp: "Settings_DspChain.Text"
        case .status: "Settings_Status.Text"
        case .interface: "Settings_Interface.Text"
        case .hotkeys: "Settings_Hotkeys.Text"
        case .computers: "Settings_Computers.Text"
        case .reset: "Reset_Title.Text"
        case .about: "Settings_About.Text"
        }
    }

    var link: String { self == .volume ? "Settings_Dsp.Text" : title }

    /// The link over the card, which stands out while the card is the one read.
    var group: SettingsSection { self == .crossfade || self == .dsp ? .volume : self }
}

struct SettingsView: View {
    let model: AppModel
    @State private var shown: SettingsSection?
    /// The cards whose top has reached the upper third of the view.
    @State private var reached: Set<SettingsSection> = []
    @State private var atEnd = false
    @State private var progress = SettingsProgress()

    var body: some View {
        let words = model.words
        let current = atEnd ? .about : SettingsSection.allCases.last(where: reached.contains) ?? .library
        VStack(alignment: .leading, spacing: 12) {
            VStack(alignment: .leading, spacing: 0) {
                Text(words("Settings_Title.Text")).font(TextStyle.title.font).accessibilityAddTraits(.isHeader)
                Flow {
                    ForEach(SettingsSection.linked, id: \.self) { section in
                        let here = current.group == section
                        Button { show(section) } label: {
                            Text(words(section.link)).fontWeight(here ? .semibold : .regular)
                                .foregroundStyle(model.look.color(.accentTextFillColorPrimary)).padding(.horizontal, 11).frame(height: 32)
                        }
                        .buttonStyle(SubtleButtonStyle())
                        .accessibilityAddTraits(here ? .isSelected : [])
                    }
                }
                .padding(.leading, -11)
            }
            ScrollView {
                if model.opening == .open {
                    VStack(alignment: .leading, spacing: 16) {
                        ForEach(SettingsSection.allCases, id: \.self) { section in
                            SettingsCard(model: model, progress: progress, section: section)
                                .onGeometryChange(for: Bool.self) {
                                    $0.frame(in: .scrollView).minY <= ($0.bounds(of: .scrollView)?.height ?? 0) / 3
                                } action: { if $0 { reached.insert(section) } else { reached.remove(section) } }
                        }
                    }
                    .scrollTargetLayout()
                    .frame(maxWidth: 820, alignment: .leading)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(.trailing, 16).padding(.bottom, 24)
                    .onGeometryChange(for: Bool.self) {
                        $0.frame(in: .scrollView).maxY <= ($0.bounds(of: .scrollView)?.height ?? 0) + 1
                    } action: { atEnd = $0 }
                }
            }
            .scrollPosition(id: $shown, anchor: .top)
        }
        .padding(EdgeInsets(top: 16, leading: 24, bottom: 0, trailing: 8))
        .frame(minWidth: 620, idealWidth: 880, maxWidth: .infinity, minHeight: 420, idealHeight: 760, maxHeight: .infinity)
        .background(model.look.color(.solidBackgroundFillColorBase))
        .font(TextStyle.body.font)
        .foregroundStyle(model.look.color(.textFillColorPrimary))
        .tint(model.look.color(.accentFillColorDefault))
        .environment(\.look, model.look)
        .navigationTitle(words("Settings_Title.Text"))
        .onChange(of: model.settingsAsked, initial: true) {
            guard let asked = model.settingsAsked else { return }
            model.settingsAsked = nil
            show(asked)
        }
        .task(id: model.opening) { await progress.follow(model) }
    }

    /// Cleared first, as scrolling within a card leaves it the one shown; and once the cards are laid out.
    private func show(_ section: SettingsSection) {
        shown = nil
        Task { shown = section }
    }
}

/// What the Server does beside playing, read each second while the settings are open.
@MainActor
@Observable
final class SettingsProgress {
    private(set) var scan = Server.LibraryScanProgress()
    private(set) var loudness = Server.LoudnessProgress()
    private(set) var files = Server.FileCheckProgress()
    private(set) var problems: [Server.FileProblem] = []
    private(set) var discord = Server.DiscordStatus()

    func follow(_ model: AppModel) async {
        while !Task.isCancelled, model.opening == .open, model.link != nil {
            await read(model)
            try? await Task.sleep(for: .seconds(1))
        }
    }

    func read(_ model: AppModel) async {
        guard let link = model.link else { return }
        if let scan = try? await link.read({ bridge, _ in bridge.scanProgress() }) {
            // The folders are scanned once they are added, and one scanned may come online.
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
    }
}

private struct SettingsCard: View {
    let model: AppModel
    let progress: SettingsProgress
    let section: SettingsSection
    @Environment(\.look) private var look

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(spacing: 12) {
                section.icon.text(size: 20).accessibilityHidden(true)
                Text(model.words(section.title)).font(TextStyle.subtitle.font).accessibilityAddTraits(.isHeader)
            }
            content
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(MainWindowSize.SettingsCardStyle.padding)
        .background(look.color(.cardBackgroundFillColorDefault),
                    in: RoundedRectangle(cornerRadius: MainWindowSize.SettingsCardStyle.cornerRadius))
        .overlay {
            RoundedRectangle(cornerRadius: MainWindowSize.SettingsCardStyle.cornerRadius)
                .strokeBorder(look.color(.cardStrokeColorDefault))
        }
    }

    @ViewBuilder private var content: some View {
        switch section {
        case .library: LibrarySettings(model: model, progress: progress)
        case .outputs: OutputsSettings(model: model)
        case .playback: PlaybackSettings(model: model)
        case .volume: VolumeSettings(model: model, progress: progress)
        case .crossfade: CrossfadeSettings(model: model)
        case .dsp: DspSettings(model: model)
        case .status: StatusSettings(model: model)
        case .interface: InterfaceSettings(model: model, progress: progress)
        case .hotkeys: HotkeySettings(model: model)
        case .computers: ComputersSettings(model: model)
        case .reset: ResetSettings(model: model)
        case .about: AboutSettings(model: model)
        }
    }
}

// MARK: Controls

/// Side by side, in as many lines as it takes.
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

/// A control under its name.
struct Labelled<Control: View>: View {
    let name: String
    var note = ""
    @ViewBuilder let control: Control
    @Environment(\.look) private var look

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(name).accessibilityHidden(true)
            control.labelsHidden()
            if !note.isEmpty {
                Text(note).font(TextStyle.caption.font).foregroundStyle(look.color(.textFillColorSecondary))
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }
}

/// One of several, as WinUI's combo box.
struct Choice<Value: Hashable>: View {
    let name: String
    var note = ""
    var width: CGFloat = 360
    @Binding var value: Value
    let choices: [(Value, String)]

    var body: some View {
        Labelled(name: name, note: note) {
            Picker(name, selection: $value) {
                ForEach(choices, id: \.0) { Text($0.1).tag($0.0) }
            }
            .frame(width: width, alignment: .leading).textTint()
        }
    }
}

extension View {
    /// A pop-up button writes its choice in the tint, and a white accent's fill reads as switched off in the light theme.
    func textTint() -> some View { modifier(TextTint()) }
}

private struct TextTint: ViewModifier {
    @Environment(\.look) private var look

    func body(content: Content) -> some View { content.tint(look.color(.textFillColorPrimary)) }
}

/// A switch with what it does beside it.
struct Switch: View {
    var name = ""
    let text: String
    @Binding var on: Bool

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            if !name.isEmpty { Text(name).accessibilityHidden(true) }
            HStack(spacing: 10) {
                Toggle(name.isEmpty ? text : "\(name), \(text)", isOn: $on).toggleStyle(.switch).labelsHidden()
                Text(text).fixedSize(horizontal: false, vertical: true).accessibilityHidden(true)
            }
        }
    }
}

/// A number typed or stepped, kept within its range and on its step.
struct NumberField: View {
    let name: String
    var note = ""
    @Binding var value: Double
    let range: ClosedRange<Double>
    var step = 1.0

    var body: some View {
        let kept = Binding { value } set: { typed in
            let next = min(max((typed / step).rounded() * step, range.lowerBound), range.upperBound)
            if next != value { value = next }
        }
        Labelled(name: name, note: note) {
            HStack(spacing: 4) {
                TextField(name, value: kept, format: .number.grouping(.never)).textFieldStyle(.roundedBorder).frame(width: 90)
                Stepper(name, value: kept, in: range, step: step)
            }
        }
    }
}

/// A note; folded, it shows its first sentence until the rest is asked for.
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

/// A heading within a card.
struct GroupHeader: View {
    let text: String
    init(_ text: String) { self.text = text }
    var body: some View { Text(text).font(TextStyle.bodyStrong.font).padding(.top, 4).accessibilityAddTraits(.isHeader) }
}

/// A part that opens under its name, as WinUI's expander.
struct Folding<Content: View>: View {
    let title: String
    @Binding var open: Bool
    @ViewBuilder let content: Content
    @Environment(\.look) private var look

    var body: some View {
        let shape = RoundedRectangle(cornerRadius: Corner.control)
        VStack(alignment: .leading, spacing: 0) {
            Button { open.toggle() } label: {
                HStack {
                    Text(title)
                    Spacer()
                    (open ? Icon.chevronUp : .chevronDown).text(size: 12).accessibilityHidden(true)
                }
                .padding(.horizontal, 16).frame(height: 44)
            }
            .buttonStyle(SubtleButtonStyle())
            .accessibilityAddTraits(open ? .isSelected : [])
            if open {
                Rectangle().fill(look.color(.cardStrokeColorDefault)).frame(height: 1)
                content.padding(12).frame(maxWidth: .infinity, alignment: .leading)
            }
        }
        .background(look.color(.cardBackgroundFillColorDefault), in: shape)
        .overlay { shape.strokeBorder(look.color(.cardStrokeColorDefault)) }
    }
}

extension AppModel {
    /// A setting as a control shows and changes it.
    func setting<Value>(_ read: @escaping (Server.SettingsDto) -> Value,
                        _ write: @escaping (inout Server.SettingsDto, Value) -> Void) -> Binding<Value> {
        Binding { read(self.settings) } set: { value in self.change { write(&$0, value) } }
    }
}

enum CamelPlayerWindow { static let id = "main" }
