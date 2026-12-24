// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI

/// The bar across the bottom of the window (docs/Plan.md §8.1).
struct PlaybackBar: View {
    let model: AppModel
    @Binding var queueOpen: Bool
    @Environment(\.look) private var look

    private var words: Words { model.words }
    private var hasTrack: Bool { model.answers && !model.track.path.isEmpty }

    var body: some View {
        VStack(spacing: 0) {
            line(model.alerts.error) { model.alerts.error = nil }
            line(model.alerts.receiver) { model.alerts.receiver = nil }
            line(model.alerts.skipped) { model.alerts.skipped = nil }
            line(model.alerts.damaged) { model.alerts.damaged = nil }
            VStack(spacing: 4) {
                Timeline(model: model)
                HStack(spacing: 8) {
                    HStack(spacing: 16) {
                        TrackLinks(model: model)
                        HStack(spacing: 8) {
                            toggle(.arrowShuffle, "Tip_Shuffle", on: model.shown.queue.shuffle) { model.shuffle() }.disabled(!model.answers)
                            button(.previous, "Tip_Previous") { model.submit(.Previous) }.disabled(!hasTrack)
                        }
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                    PlayButton(model: model, errorClosed: model.alerts.error == nil && model.alerts.skipped == nil).disabled(!hasTrack)
                    HStack(spacing: 8) {
                        button(.next, "Tip_Next") { model.submit(.Next) }.disabled(!hasTrack)
                        let mode = model.shown.queue.repeat
                        toggle(mode == .One ? .arrowRepeat1 : .arrowRepeatAll,
                               mode == .Off ? "Tip_RepeatOff" : mode == .One ? "Tip_RepeatOne" : "Tip_RepeatAll",
                               on: mode != .Off) { model.nextRepeat() }.disabled(!model.answers)
                        Status(model: model).frame(maxWidth: .infinity, alignment: .trailing)
                        HStack(spacing: 12) {
                            ZoneButton(model: model)
                            VolumeButton(model: model).disabled(!model.answers)
                            favorite
                            toggle(.textBulletListLtr, "Tip_Queue", on: queueOpen) { queueOpen.toggle() }
                        }
                        .layoutPriority(1)
                    }
                    .frame(maxWidth: .infinity)
                }
            }
            .padding(EdgeInsets(top: 8, leading: 24, bottom: 12, trailing: 24))
        }
        .background(look.color(.layerFillColorDefault))
        .contentShape(Rectangle())
        .onTapGesture { model.toggleNowPlaying() }
        .overlay(alignment: .top) { Rectangle().fill(look.color(.cardStrokeColorDefault)).frame(height: 1) }
        .disabled(model.opening != .open)
    }

    @ViewBuilder private func line(_ bar: Alerts.Bar?, _ close: @escaping () -> Void) -> some View {
        if let bar {
            InfoBar(title: bar.title, message: bar.message, closeName: words("Error_LibraryClose"), kind: bar.kind,
                    closable: bar.closable, close: close)
        }
    }

    private func button(_ icon: Icon, _ key: String, _ act: @escaping () -> Void) -> some View {
        Button(action: act) { icon.text(size: 20) }.buttonStyle(RoundButtonStyle()).help(words(key)).accessibilityLabel(words(key))
    }

    private func toggle(_ icon: Icon, _ key: String, on: Bool, _ act: @escaping () -> Void) -> some View {
        Button(action: act) { icon.text(size: 20) }.buttonStyle(RoundButtonStyle(on: on)).help(words(key)).accessibilityLabel(words(key))
    }

    private var favorite: some View {
        let on = model.track.favorite, name = words(on ? "Marks_FavoriteOn" : "Marks_FavoriteOff")
        return Button { model.setFavorite(!on, files: [model.track.file]) } label: {
            if on { Icon.heartFilled.text(size: 20).foregroundStyle(look.color(.accentTextFillColorPrimary)) } else { Icon.heart.text(size: 20) }
        }
        .buttonStyle(RoundButtonStyle(size: 48)).help(name).accessibilityLabel(name).disabled(model.track.file == 0 || !model.answers)
    }
}

/// The waveform or a plain line to seek on, with the time.
private struct Timeline: View {
    let model: AppModel
    @Environment(\.look) private var look
    @State private var dragged: Double?
    @State private var pointed: CGFloat?

    var body: some View {
        let total = model.time.total, position = min(dragged ?? model.time.position, max(total, 1))
        let enabled = model.answers && !model.track.path.isEmpty && total > 0, words = model.words
        HStack(spacing: 12) {
            GeometryReader { geometry in
                let travel = max(1, geometry.size.width - 20), x = total > 0 ? travel * position / total : 0
                let second = { (place: CGFloat) in Double(min(max((place - 10) / travel, 0), 1)) * total }
                ZStack(alignment: .leading) {
                    Track(peaks: model.settings.waveform.enabled ? model.peaks : [], played: x).frame(width: travel, height: 26).padding(.horizontal, 10)
                    if enabled {
                        Circle().fill(look.color(.controlSolidFillColorDefault))
                            .overlay { Circle().strokeBorder(look.color(.controlStrokeColorDefault)) }
                            .overlay { Circle().fill(look.color(.accentFillColorDefault)).padding(pointed == nil ? 5 : 4) }
                            .frame(width: 20, height: 20).offset(x: x)
                    }
                }
                .frame(maxHeight: .infinity)
                .contentShape(Rectangle())
                .overlay(alignment: .topLeading) {
                    if enabled, let pointed {
                        Text(clockText(second(pointed))).font(TextStyle.caption.font).padding(.horizontal, 8).padding(.vertical, 4)
                            .background(look.color(.solidBackgroundFillColorQuarternary), in: RoundedRectangle(cornerRadius: Corner.control))
                            .overlay { RoundedRectangle(cornerRadius: Corner.control).strokeBorder(look.color(.controlStrokeColorDefault)) }
                            .fixedSize().frame(width: 80).offset(x: pointed - 40, y: -28).allowsHitTesting(false)
                    }
                }
                .onContinuousHover { phase in
                    if case .active(let point) = phase { pointed = point.x } else { pointed = nil }
                }
                .gesture(DragGesture(minimumDistance: 0)
                    .onChanged { (dragged, pointed) = (second($0.location.x), $0.location.x) }
                    .onEnded {
                        model.seek(to: second($0.location.x))
                        dragged = nil
                    }, isEnabled: enabled)
                .onChange(of: enabled) { if !enabled { dragged = nil } }
            }
            .frame(height: 32)
            .accessibilityElement()
            .accessibilityLabel(words("Player_Position.AutomationProperties.Name"))
            .accessibilityValue("\(clockText(position)) / \(clockText(total))")
            .accessibilityAdjustableAction { model.skip(forward: $0 == .increment) }
            SleepMark(model: model)
            Text(verbatim: "\(clockText(position)) / \(clockText(total))").font(TextStyle.caption.font).monospacedDigit()
                .foregroundStyle(look.color(.textFillColorSecondary)).frame(minWidth: 100, alignment: .trailing)
                .accessibilityHidden(true)
        }
    }

    private struct Track: View {
        let peaks: [UInt8]
        let played: CGFloat
        @Environment(\.look) private var look

        var body: some View {
            if peaks.isEmpty {
                Capsule().fill(look.color(.controlStrongFillColorDefault)).frame(height: 4)
                    .overlay(alignment: .leading) { Capsule().fill(Color(nsColor: look.played)).frame(width: played) }
            } else {
                Waveform(peaks: peaks).fill(look.color(.controlStrongFillColorDefault))
                    .overlay {
                        Waveform(peaks: peaks).fill(Color(nsColor: look.played))
                            .mask(alignment: .leading) { Rectangle().frame(width: played) }
                    }
                    .modifier(FadeIn())
            }
        }
    }

    private struct FadeIn: ViewModifier {
        @State private var shown = false

        func body(content: Content) -> some View {
            content.opacity(shown ? 1 : 0).onAppear { withAnimation(.linear(duration: 0.3)) { shown = true } }
        }
    }
}

/// Thin bars about the middle, 2 points wide every 3.
struct Waveform: Shape {
    let peaks: [UInt8]

    static func bars(_ peaks: [UInt8], _ count: Int) -> [UInt8] {
        (0..<count).map { bar in
            let from = bar * peaks.count / count, to = max(from + 1, (bar + 1) * peaks.count / count)
            return peaks[from..<min(to, peaks.count)].max() ?? 0
        }
    }

    func path(in rect: CGRect) -> Path {
        var path = Path()
        for (index, peak) in Self.bars(peaks, Int(rect.width / 3)).enumerated() {
            let height = max(1, CGFloat(peak) / 255 * rect.height)
            path.addRect(CGRect(x: CGFloat(index) * 3, y: (rect.height - height) / 2, width: 2, height: height))
        }
        return path
    }
}

private func clockText(_ seconds: Double) -> String { clock(Int64(max(0, seconds) * 1000)) }

private struct SleepMark: View {
    let model: AppModel
    @Environment(\.look) private var look

    var body: some View {
        if let sleep = model.sleep {
            TimelineView(.periodic(from: .now, by: 1)) { context in
                let words = model.words
                let left = clock(max(0, sleep.endsAt - Int64(context.date.timeIntervalSince1970 * 1000)))
                let text = sleep.kind == .AfterTrack ? words("Sleep_LeftTrack") : sleep.kind == .AfterAlbum ? words("Sleep_LeftAlbum") : left
                let said = words("Sleep_Left", sleep.kind == .AtTime ? words("Sleep_LeftTime", left) : text)
                HStack(spacing: 4) {
                    Icon.weatherMoon.text(size: 12)
                    Text(text).font(TextStyle.caption.font).monospacedDigit()
                }
                .foregroundStyle(look.color(.textFillColorSecondary)).help(said)
                .accessibilityElement(children: .ignore).accessibilityLabel(said)
            }
        }
    }
}

/// The cover, which shows Now Playing, and the title over the artists and the album, each opening its page.
private struct TrackLinks: View {
    let model: AppModel
    @Environment(\.look) private var look
    @State private var cover: CGImage?

    var body: some View {
        let track = model.track, words = model.words, tip = words(model.nowPlaying == .Closed ? "NowPlaying_Show" : "NowPlaying_Hide")
        HStack(spacing: 8) {
            Button { model.toggleNowPlaying() } label: {
                ZStack {
                    Icon.album.text(size: 28).opacity(0.4)
                    if let cover { Image(decorative: cover, scale: 1).resizable().scaledToFit() }
                }
                .frame(width: 60, height: 60).contentShape(Rectangle())
            }
            .buttonStyle(.plain).help(tip).accessibilityLabel(tip)
            VStack(alignment: .leading, spacing: 1) {
                Text(track.path.isEmpty ? words("NoFile") : track.title).font(TextStyle.bodyStrong.font).lineLimit(1).help(track.title)
                Credits(model: model).font(TextStyle.caption.font).help(track.artist)
                if !track.album.isEmpty {
                    TextLink(text: track.album) { model.openPlayingAlbum() }.font(TextStyle.caption.font).help(track.album)
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .rightClickMenu(track.path.isEmpty ? nil : { Array(model.detailsEntries(Row(value: track.path, title: track.title)).dropFirst()) })
        .task(id: track.path) {
            cover = track.path.isEmpty ? nil : model.artwork.last(.track(track.path))
            guard !track.path.isEmpty else { return }
            let found = await model.artwork.image(.track(track.path))
            if !Task.isCancelled { cover = found }
        }
    }
}

/// The artists of the track playing, each opening its page.
struct Credits: View {
    let model: AppModel
    var paint = Paint.textFillColorSecondary
    @Environment(\.look) private var look

    var body: some View {
        HStack(spacing: 0) {
            ForEach(Array(model.credit.enumerated()), id: \.offset) { index, part in
                Group {
                    if part.opens { TextLink(text: part.text, paint: paint) { model.open(part.text) } } else {
                        Text(part.text).foregroundStyle(look.color(paint))
                    }
                }
                .lineLimit(1).layoutPriority(Double(-index))
            }
        }
    }
}

/// A text that opens something, brighter under the pointer.
struct TextLink: View {
    let text: String
    var paint = Paint.textFillColorSecondary
    let act: () -> Void
    @Environment(\.look) private var look
    @State private var hovered = false

    var body: some View {
        Button(action: act) { Text(text).lineLimit(1).foregroundStyle(look.color(hovered ? .textFillColorPrimary : paint)) }
            .buttonStyle(.plain).onHover { hovered = $0 }
    }
}

/// Alone shows whether it plays: a ring turns around it while a slow source is buffered, and a dot keeps an error whose
/// line was closed.
private struct PlayButton: View {
    let model: AppModel
    let errorClosed: Bool
    @Environment(\.look) private var look

    var body: some View {
        let state = PlayState(model.shown.playback, model.settings.backend, model.words)
        Button { model.submit(.TogglePause) } label: { (state.pauses ? Icon.pause : .play).text(size: 20) }
            .buttonStyle(RoundButtonStyle(size: 48, accent: true))
            .overlay { if state.waits { Ring().frame(width: 60, height: 60).allowsHitTesting(false) } }
            .overlay(alignment: .topTrailing) {
                if state.error, errorClosed {
                    Circle().fill(look.color(.systemFillColorCritical))
                        .overlay { Circle().strokeBorder(look.color(.solidBackgroundFillColorBase), lineWidth: 2) }
                        .frame(width: 12, height: 12).padding(EdgeInsets(top: 2, leading: 0, bottom: 0, trailing: 2)).allowsHitTesting(false)
                }
            }
            .rightClickMenu { model.playMenu() }
            .help(state.tip)
            .accessibilityLabel(state.action)
            .accessibilityHint(state.tip == state.action ? "" : state.tip)
            .accessibilityAction(named: model.words("Tip_Stop")) { model.submit(.Stop) }
            .onChange(of: state.said) { announce(state.said) }
    }

    private struct Ring: View {
        @Environment(\.look) private var look
        @State private var turning = false

        var body: some View {
            Circle().trim(from: 0, to: 0.3)
                .stroke(look.color(.accentFillColorDefault), style: StrokeStyle(lineWidth: 4, lineCap: .round))
                .rotationEffect(.degrees(turning ? 360 : 0))
                .onAppear { withAnimation(.linear(duration: 1).repeatForever(autoreverses: false)) { turning = true } }
        }
    }
}

/// The lamp that opens the signal path, the source's badges and the DSP button. Where they do not fit the lamp's words give
/// way, then the buttons' sides.
private struct Status: View {
    let model: AppModel
    @Environment(\.look) private var look
    @Environment(\.openSettings) private var openSettings
    @State private var pathShown = false

    var body: some View {
        let path = SignalPath(model.shown, model.words)
        ViewThatFits(in: .horizontal) {
            badges(path, said: true, side: 10)
            badges(path, said: false, side: 10)
            badges(path, said: false, side: 4)
        }
        .popover(isPresented: $pathShown, arrowEdge: .top) {
            if let path { SignalPathPanel(path: path, words: model.words).popped(look) }
        }
        .onChange(of: path?.verdict) { _, verdict in if let verdict { announce(verdict) } }
    }

    private func badges(_ path: SignalPath?, said: Bool, side: CGFloat) -> some View {
        let words = model.words, tip = words("SignalPath_Lamp.ToolTipService.ToolTip")
        return HStack(spacing: 6) {
            if let path {
                Button { pathShown.toggle() } label: {
                    HStack(spacing: 6) {
                        Circle().fill(look.color(path.state.color)).frame(width: 8, height: 8)
                        if said { Text(path.verdict).font(.system(size: TextStyle.caption.size, weight: .semibold)).lineLimit(1) }
                    }
                    .badge(look, side)
                }
                .buttonStyle(BadgeButtonStyle())
                .help(said ? tip : words("SignalPath_LampTip", path.verdict, tip))
                .accessibilityLabel(path.verdict).accessibilityHint(tip)
                if path.lossy { Text(words("Badge_Lossy.Text")).font(TextStyle.caption.font).badge(look, 10) }
                if !path.bypass.isEmpty { Text(path.bypass).font(TextStyle.caption.font).badge(look, 10).help(path.bypassTip) }
            }
            let name = words("Dsp_ButtonForOutput", Zones(model.shown, words).selectedLabel), active = path?.dsp == true
            MenuButton(style: BadgeButtonStyle(), above: true, entries: { model.dspMenu {
                model.settingsAsked = .dsp
                openSettings()
            } }) {
                Text(verbatim: "DSP").font(.system(size: TextStyle.caption.size, weight: .semibold))
                    .foregroundStyle(look.color(active ? .accentTextFillColorPrimary : .textFillColorPrimary)).badge(look, side)
            }
            .help(active ? words("Dsp_ButtonActive", name) : name).accessibilityLabel(active ? words("Dsp_ButtonActive", name) : name)
        }
        .fixedSize()
    }
}

private struct BadgeButtonStyle: ButtonStyle {
    @State private var hovered = false

    func makeBody(configuration: Configuration) -> some View {
        configuration.label.opacity(configuration.isPressed ? 0.6 : hovered ? 0.8 : 1).contentShape(Capsule()).onHover { hovered = $0 }
    }
}

extension View {
    fileprivate func badge(_ look: Look, _ side: CGFloat) -> some View {
        padding(.horizontal, side).frame(height: 32)
            .background(look.color(.controlFillColorSecondary), in: Capsule())
            .overlay { Capsule().strokeBorder(look.color(.controlStrokeColorDefault)) }
    }

    /// What a panel over the bar takes from the window.
    func popped(_ look: Look) -> some View {
        font(TextStyle.body.font).foregroundStyle(look.color(.textFillColorPrimary)).tint(look.color(.accentFillColorDefault))
            .environment(\.look, look)
            // Wider than the panel, so the arrow has it too.
            .background { look.color(.solidBackgroundFillColorQuarternary).padding(-40) }
            // The window would focus its first button, which Space then presses instead of playing.
            .onDisappear { Task { NSApp.mainWindow?.makeFirstResponder(nil) } }
    }
}

/// Names the zone the window follows and opens the others.
private struct ZoneButton: View {
    let model: AppModel
    @Environment(\.look) private var look
    @State private var shown = false
    @State private var hovered = false

    var body: some View {
        let zones = Zones(model.shown, model.words), zone = model.zone(String(model.shown.selectedZone))
        let parts = zone.map(zones.parts) ?? (name: "", others: "")
        let whole = parts.others.isEmpty ? parts.name : "\(parts.name) \(parts.others)"
        Button { shown.toggle() } label: {
            HStack(spacing: 8) {
                (zone?.backend.icon ?? .speakerBox).text(size: 20).fixedSize()
                Capped(width: 160) { Text(parts.name).lineLimit(1) }.clipped()
                if !parts.others.isEmpty { Text(parts.others).fixedSize() }
                Icon.chevronUp.text(size: 10)
            }
            .padding(.horizontal, 12).frame(height: 40)
            .background(look.color(hovered ? .subtleFillColorSecondary : .subtleFillColorTransparent), in: Capsule())
            .contentShape(Capsule())
        }
        .buttonStyle(.plain).onHover { hovered = $0 }
        .help(whole).accessibilityLabel(model.words("Output_ButtonName", whole))
        .popover(isPresented: $shown, arrowEdge: .top) { ZonePicker(model: model, shown: $shown).popped(look) }
    }
}

private struct VolumeButton: View {
    let model: AppModel
    @Environment(\.look) private var look
    @State private var shown = false

    var body: some View {
        let volume = model.volume, name = name(volume)
        Button { shown.toggle() } label: {
            icon(volume).text(size: 20).overlay(alignment: .bottomTrailing) {
                if case .fixed = volume { Icon.lockClosed.text(size: 9).offset(x: 6, y: 4) }
            }
        }
        .buttonStyle(RoundButtonStyle())
        .overlay { PointerCatcher(wheel: { model.turn(by: Double($0)) }) }
        .help(name).accessibilityLabel(name)
        .popover(isPresented: $shown, arrowEdge: .top) { VolumePanel(model: model, shown: $shown).padding(16).popped(look) }
    }

    private func name(_ volume: AppModel.Volume) -> String {
        let words = model.words, muted = words("SignalPath_Muted")
        return switch volume {
        case .fixed(let title): title
        case .software(let db, let off): words("Volume_Level", off ? muted : decibels(db))
        case .player(_, let shown, let off): words("Volume_Level", off ? muted : shown)
        }
    }

    private func icon(_ volume: AppModel.Volume) -> Icon {
        switch volume {
        case .fixed: .speaker2
        case .software(let db, let muted): muted ? .speakerMute : db > -10 ? .speaker2 : db > -30 ? .speaker1 : .speaker0
        case .player(let level, _, let muted): muted ? .speakerMute : level > 66 ? .speaker2 : level > 33 ? .speaker1 : .speaker0
        }
    }
}

private struct VolumePanel: View {
    let model: AppModel
    @Binding var shown: Bool
    @Environment(\.look) private var look
    @Environment(\.openSettings) private var openSettings

    var body: some View {
        let words = model.words
        switch model.volume {
        case .fixed(let title):
            VStack(alignment: .leading, spacing: 4) {
                Text(title).font(TextStyle.bodyStrong.font)
                Text(words("Volume_FixedNote.Text")).font(TextStyle.caption.font).foregroundStyle(look.color(.textFillColorSecondary))
                    .fixedSize(horizontal: false, vertical: true)
                LinkButton(words("Volume_Settings.Content")) {
                    shown = false
                    model.settingsAsked = .volume
                    openSettings()
                }
                .padding(.leading, -11)
            }
            .frame(width: 240, alignment: .leading)
        case .software(let db, let muted):
            level(decibels(db), muted) {
                LevelSlider(level: db, range: Bridge.quietestDb()...0, vertical: true, name: words("Volume_Slider.AutomationProperties.Name"),
                            said: decibels(db)) { model.setVolume($0) }
            }
        case .player(let value, let text, let muted):
            VStack(spacing: 8) {
                level(text, muted) {
                    LevelSlider(level: Double(value), range: 0...100, vertical: true, name: words("Volume_Slider.AutomationProperties.Name"),
                                said: text) { model.setPlayerVolume(Int($0.rounded())) }
                }
                // Each receiver of an AirPlay group, under the group's own.
                if model.shown.playback.receivers.size() > 1 {
                    ForEach(Array(model.shown.playback.receivers), id: \.id) { receiver in
                        VStack(alignment: .leading, spacing: 0) {
                            let name = String(receiver.name)
                            Text(name).font(TextStyle.caption.font)
                            LevelSlider(level: Double(receiver.level), range: 0...100, vertical: false, name: words("Volume_ReceiverSlider", name),
                                        said: "\(receiver.level)") { model.setReceiverVolume(String(receiver.id), Int($0.rounded())) }
                        }
                        .frame(width: 160)
                    }
                }
            }
        }
    }

    private func level(_ text: String, _ muted: Bool, @ViewBuilder _ slider: () -> some View) -> some View {
        let mute = model.words(muted ? "Volume_Unmute" : "Volume_Mute")
        return VStack(spacing: 8) {
            Text(text).font(TextStyle.caption.font).monospacedDigit().frame(minWidth: 60)
            slider().frame(width: 24, height: 160).overlay { PointerCatcher(wheel: { model.turn(by: Double($0)) }) }
            Button { model.mute() } label: { (muted ? Icon.speakerMute : .speaker2).text(size: 16) }
                .buttonStyle(RoundButtonStyle()).help(mute).accessibilityLabel(mute)
        }
    }
}

/// A slider that stays where it was left until what it moves has settled there.
private struct LevelSlider: NSViewRepresentable {
    let level: Double
    let range: ClosedRange<Double>
    let vertical: Bool
    let name: String
    let said: String
    let moved: (Double) -> Void
    @Environment(\.look) private var look

    func makeCoordinator() -> Mover { Mover() }

    func makeNSView(context: Context) -> NSSlider {
        let slider = NSSlider(value: level, minValue: range.lowerBound, maxValue: range.upperBound, target: context.coordinator,
                              action: #selector(Mover.move(_:)))
        slider.isVertical = vertical
        return slider
    }

    func updateNSView(_ slider: NSSlider, context: Context) {
        context.coordinator.moved = moved
        slider.trackFillColor = look.nsColor(.accentFillColorDefault)
        slider.setAccessibilityLabel(name)
        slider.setAccessibilityValueDescription(said)
        if context.coordinator.at.map({ .now - $0 > .seconds(2) }) ?? true, slider.doubleValue != level { slider.doubleValue = level }
    }

    @MainActor
    final class Mover: NSObject {
        var moved: ((Double) -> Void)?
        var at: ContinuousClock.Instant?

        @objc func move(_ slider: NSSlider) {
            at = .now
            moved?(slider.doubleValue)
            slider.noteFocusRingMaskChanged()
        }
    }
}
