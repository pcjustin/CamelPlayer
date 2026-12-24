// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import SwiftUI

/// The window's material, where Windows 11 shows Mica.
struct Backdrop: NSViewRepresentable {
    func makeNSView(context: Context) -> NSVisualEffectView {
        let view = NSVisualEffectView()
        view.material = .underWindowBackground
        view.blendingMode = .behindWindow
        return view
    }

    func updateNSView(_ view: NSVisualEffectView, context: Context) {}
}

/// Makes the window's title bar as high as the app's own, its buttons in the middle. AppKit lays it out again as the window
/// changes, so each time it is put back.
struct TitleBarHeight: NSViewRepresentable {
    let height: CGFloat

    func makeNSView(context: Context) -> Marker { Marker(height) }
    func updateNSView(_ view: Marker, context: Context) {}

    final class Marker: NSView {
        private let height: CGFloat
        private var watching: [NSObjectProtocol] = []

        init(_ height: CGFloat) {
            self.height = height
            super.init(frame: .zero)
        }

        required init?(coder: NSCoder) { nil }

        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            watching.forEach(NotificationCenter.default.removeObserver)
            watching = []
            guard let window else { return }
            for name in [NSWindow.didResizeNotification, NSWindow.didUpdateNotification] {
                watching.append(NotificationCenter.default.addObserver(forName: name, object: window, queue: nil) { [weak self] _ in
                    MainActor.assumeIsolated { self?.place() }
                })
            }
            place()
            // No button holds the keyboard until Tab gives it one, so Space plays and pauses.
            DispatchQueue.main.async { [weak window] in window?.makeFirstResponder(nil) }
        }

        private func place() {
            guard let window, !window.styleMask.contains(.fullScreen),
                  let container = window.standardWindowButton(.closeButton)?.superview?.superview, let frame = container.superview
            else { return }
            let wanted = NSRect(x: 0, y: frame.bounds.height - height, width: frame.bounds.width, height: height)
            if container.frame != wanted { container.frame = wanted }
            for kind in [NSWindow.ButtonType.closeButton, .miniaturizeButton, .zoomButton] {
                guard let button = window.standardWindowButton(kind) else { continue }
                let y = (height - button.frame.height) / 2
                if button.frame.minY != y { button.setFrameOrigin(NSPoint(x: button.frame.minX, y: y)) }
            }
        }
    }
}

extension View {
    /// In place of SwiftUI's own, whose tooltips never come up in the title bar and the playback bar.
    func help(_ text: String) -> some View { tooltip(text).accessibilityHint(text) }

    /// Of a text cut short, which a screen reader reads whole already.
    func tooltip(_ text: String) -> some View { background(Tooltip(text: text)) }
}

private struct Tooltip: NSViewRepresentable {
    let text: String

    func makeNSView(context: Context) -> Area { Area() }
    func updateNSView(_ view: Area, context: Context) { view.toolTip = text.isEmpty ? nil : text }

    /// Leaves the clicks to what it lies behind.
    final class Area: NSView {
        override func hitTest(_ point: NSPoint) -> NSView? { nil }
    }
}

/// A button without a frame until the pointer is on it, as WinUI's subtle buttons.
struct SubtleButtonStyle: ButtonStyle {
    var selected = false
    @Environment(\.look) private var look
    @State private var hovered = false

    func makeBody(configuration: Configuration) -> some View {
        let fill: Paint = configuration.isPressed ? .subtleFillColorTertiary
            : hovered || selected ? .subtleFillColorSecondary : .subtleFillColorTransparent
        configuration.label
            .contentShape(Rectangle())
            .background(look.color(fill), in: RoundedRectangle(cornerRadius: Corner.control))
            .onHover { hovered = $0 }
    }
}

/// WinUI's standard button, or with `accent` its accent one.
struct FilledButtonStyle: ButtonStyle {
    var accent = false
    @Environment(\.look) private var look
    @Environment(\.isEnabled) private var enabled
    @State private var hovered = false

    func makeBody(configuration: Configuration) -> some View {
        let fills: (rest: Paint, over: Paint, pressed: Paint, disabled: Paint) = accent
            ? (.accentFillColorDefault, .accentFillColorSecondary, .accentFillColorTertiary, .accentFillColorDisabled)
            : (.controlFillColorDefault, .controlFillColorSecondary, .controlFillColorTertiary, .controlFillColorDisabled)
        let text: Paint = accent
            ? enabled ? .textOnAccentFillColorPrimary : .textOnAccentFillColorDisabled
            : enabled ? .textFillColorPrimary : .textFillColorDisabled
        let shape = RoundedRectangle(cornerRadius: Corner.control)
        configuration.label
            .font(TextStyle.body.font)
            .foregroundStyle(look.color(text))
            .padding(EdgeInsets(top: 5, leading: 11, bottom: 6, trailing: 11))
            .frame(minHeight: 32)
            .background(
                look.color(!enabled ? fills.disabled : configuration.isPressed ? fills.pressed : hovered ? fills.over : fills.rest),
                in: shape)
            .overlay { shape.strokeBorder(look.color(accent ? .controlStrokeColorOnAccentDefault : .controlStrokeColorDefault)) }
            .contentShape(shape)
            .onHover { hovered = $0 }
    }
}

/// The playback bar's round button; `on` marks a switch that is on, and `accent` the one that plays.
struct RoundButtonStyle: ButtonStyle {
    var size: CGFloat = 40
    var on = false
    var accent = false
    @Environment(\.look) private var look
    @Environment(\.isEnabled) private var enabled
    @State private var hovered = false

    func makeBody(configuration: Configuration) -> some View {
        let filled = on || accent
        let fill: Paint = filled
            ? !enabled ? .accentFillColorDisabled : configuration.isPressed ? .accentFillColorTertiary
                : hovered ? .accentFillColorSecondary : .accentFillColorDefault
            : !enabled ? .subtleFillColorTransparent : configuration.isPressed ? .subtleFillColorTertiary
                : hovered ? .subtleFillColorSecondary : .subtleFillColorTransparent
        let text: Paint = filled
            ? enabled ? .textOnAccentFillColorPrimary : .textOnAccentFillColorDisabled
            : enabled ? .textFillColorPrimary : .textFillColorDisabled
        configuration.label
            .foregroundStyle(look.color(text))
            .frame(width: size, height: size)
            .background(look.color(fill), in: Circle())
            .contentShape(Circle())
            .onHover { hovered = $0 }
            .accessibilityAddTraits(on ? .isSelected : [])
    }
}

/// As wide as what it holds, up to `width`, and less where there is no room; left out where only
/// an ellipsis would fit.
struct Capped: Layout {
    let width: CGFloat

    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        let room = min(width, proposal.width ?? width), whole = subviews[0].sizeThatFits(.unspecified)
        return room < min(40, whole.width) ? .zero : subviews[0].sizeThatFits(.init(width: room, height: proposal.height))
    }

    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        subviews[0].place(at: bounds.origin, proposal: .init(bounds.size))
    }
}

extension View {
    /// The menu of a right click, which a screen reader and Full Keyboard Access open too.
    @ViewBuilder func rightClickMenu(_ menu: (() -> [MenuEntry])?) -> some View {
        if let menu {
            overlay(PointerCatcher(menu: menu)).accessibilityAction(.showMenu) {
                NSMenu(menu()).popUp(positioning: nil, at: NSEvent.mouseLocation, in: nil)
            }
        } else { self }
    }
}

/// Over a view, takes the wheel and the menu clicks that SwiftUI gives no say in, and leaves every other click to it.
struct PointerCatcher: NSViewRepresentable {
    var menu: (() -> [MenuEntry])?
    /// Turned up, by so many notches.
    var wheel: ((Int) -> Void)?

    func makeNSView(context: Context) -> Catcher { Catcher() }
    func updateNSView(_ view: Catcher, context: Context) { (view.entries, view.wheel) = (menu, wheel) }

    final class Catcher: NSView {
        var entries: (() -> [MenuEntry])?
        var wheel: ((Int) -> Void)?
        private var turned: CGFloat = 0

        override func hitTest(_ point: NSPoint) -> NSView? {
            guard let event = NSApp.currentEvent else { return nil }
            let mine = switch event.type {
            case .scrollWheel: wheel != nil
            case .rightMouseDown, .rightMouseUp: entries != nil
            case .leftMouseDown: entries != nil && event.modifierFlags.contains(.control)
            default: false
            }
            return mine ? super.hitTest(point) : nil
        }

        override func menu(for event: NSEvent) -> NSMenu? { entries.map { NSMenu($0()) } }

        override func scrollWheel(with event: NSEvent) {
            // The fingers going up turn it up, whichever way the Mac scrolls; a trackpad's ten points are a notch.
            let up = event.scrollingDeltaY * (event.isDirectionInvertedFromDevice ? -1 : 1)
            turned += event.hasPreciseScrollingDeltas ? up / 10 : up
            let notches = turned.rounded(.towardZero)
            turned -= notches
            if notches != 0 { wheel?(Int(notches)) }
        }
    }
}

/// A line over the page with something to know, as WinUI's InfoBar.
struct InfoBar: View {
    let title: String
    let message: String
    let closeName: String
    var kind = Kind.warning
    /// Of something under way; negative while it cannot be told.
    var percent: Int?
    var actions: [(title: String, act: () -> Void)] = []
    var closable = true
    let close: () -> Void
    @Environment(\.look) private var look

    enum Kind { case told, done, warning, failed }

    private var marks: (icon: Icon, color: Paint, ground: Paint) {
        switch kind {
        case .told: (.info, .systemFillColorAttention, .systemFillColorAttentionBackground)
        case .done: (.info, .systemFillColorSuccess, .systemFillColorSuccessBackground)
        case .warning: (.warning, .systemFillColorCaution, .systemFillColorCautionBackground)
        case .failed: (.warning, .systemFillColorCritical, .systemFillColorCriticalBackground)
        }
    }

    var body: some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            marks.icon.text(size: 16).foregroundStyle(look.color(marks.color)).accessibilityHidden(true)
            VStack(alignment: .leading, spacing: 4) {
                if !title.isEmpty { Text(title).font(TextStyle.bodyStrong.font) }
                if !message.isEmpty { Text(message).font(TextStyle.body.font).textSelection(.enabled) }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            if let percent {
                ProgressView(value: percent < 0 ? nil : Double(percent), total: 100).progressViewStyle(.linear).frame(width: 240)
                    .accessibilityLabel(title)
            }
            ForEach(Array(actions.enumerated()), id: \.offset) { _, action in
                Button(action.title, action: action.act).buttonStyle(FilledButtonStyle())
            }
            if closable {
                Button(action: close) { Icon.dismiss.text(size: 16).frame(width: 32, height: 32) }
                    .buttonStyle(SubtleButtonStyle())
                    .accessibilityLabel(closeName)
            }
        }
        .padding(EdgeInsets(top: 8, leading: 16, bottom: 8, trailing: 8))
        .background(look.color(marks.ground))
        .overlay(alignment: .bottom) { Rectangle().fill(look.color(.cardStrokeColorDefault)).frame(height: 1) }
    }
}
