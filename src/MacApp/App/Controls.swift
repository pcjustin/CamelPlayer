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

/// A line over the page with something to know, as WinUI's InfoBar.
struct InfoBar: View {
    let title: String
    let message: String
    let closeName: String
    var kind = Kind.warning
    var actions: [(title: String, act: () -> Void)] = []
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
                Text(title).font(TextStyle.bodyStrong.font)
                if !message.isEmpty { Text(message).font(TextStyle.body.font).textSelection(.enabled) }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            ForEach(Array(actions.enumerated()), id: \.offset) { _, action in
                Button(action.title, action: action.act).buttonStyle(FilledButtonStyle())
            }
            Button(action: close) { Icon.dismiss.text(size: 16).frame(width: 32, height: 32) }
                .buttonStyle(SubtleButtonStyle())
                .accessibilityLabel(closeName)
        }
        .padding(EdgeInsets(top: 8, leading: 16, bottom: 8, trailing: 8))
        .background(look.color(marks.ground))
        .overlay(alignment: .bottom) { Rectangle().fill(look.color(.cardStrokeColorDefault)).frame(height: 1) }
    }
}
