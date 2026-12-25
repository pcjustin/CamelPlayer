// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import SwiftUI

/// An entry of a context menu or of a button's.
struct MenuEntry {
    var title = ""
    var icon: Icon?
    var checked = false
    var enabled = true
    var children: [MenuEntry]?
    /// Shown beside it, with ⌘; what has the keyboard takes the key itself.
    var key = ""
    var action: (@MainActor () -> Void)?
    /// Asked as the menu opens; the entry shows once it holds.
    private(set) var condition: (@MainActor () async -> Bool)?

    init(title: String = "", icon: Icon? = nil, checked: Bool = false, enabled: Bool = true, children: [MenuEntry]? = nil,
         key: String = "", action: (@MainActor () -> Void)? = nil) {
        (self.title, self.icon, self.checked, self.enabled) = (title, icon, checked, enabled)
        (self.children, self.key, self.action) = (children, key, action)
    }

    func shown(when condition: @escaping @MainActor () async -> Bool) -> MenuEntry {
        var entry = self
        entry.condition = condition
        return entry
    }

    static var separator: MenuEntry { MenuEntry() }
}

/// A menu item that does its own work.
@MainActor
private final class ActingItem: NSMenuItem {
    private let act: @MainActor () -> Void

    init(_ title: String, _ act: @escaping @MainActor () -> Void) {
        self.act = act
        super.init(title: title, action: #selector(run), keyEquivalent: "")
        target = self
    }

    required init(coder: NSCoder) { fatalError() }

    @objc private func run() { act() }
}

@MainActor
extension NSMenu {
    convenience init(_ entries: [MenuEntry]) {
        self.init()
        autoenablesItems = false
        for entry in entries {
            guard entry.action != nil || entry.children != nil else {
                addItem(.separator())
                continue
            }
            let item = entry.action.map { ActingItem(entry.title, $0) } ?? NSMenuItem(title: entry.title, action: nil, keyEquivalent: "")
            item.image = entry.icon?.image
            item.state = entry.checked ? .on : .off
            item.isEnabled = entry.enabled
            item.keyEquivalent = entry.key
            if let children = entry.children { item.submenu = NSMenu(children) }
            if let when = entry.condition {
                item.isHidden = true
                Task { if await when() { item.isHidden = false } }
            }
            addItem(item)
        }
    }
}

extension Icon {
    /// For a menu, which tints it.
    var image: NSImage {
        let icon = self
        let image = NSImage(size: NSSize(width: 16, height: 16), flipped: true) { rect in
            guard let context = NSGraphicsContext.current?.cgContext else { return false }
            let line = DrawnLine(icon, size: 16, .black)
            line.draw(x: rect.midX - line.width / 2, middle: rect.midY, in: context)
            return true
        }
        image.isTemplate = true
        return image
    }
}

/// A button whose menu opens beneath it, or above.
struct MenuButton<Label: View, Style: ButtonStyle>: View {
    let style: Style
    var above = false
    let entries: () -> [MenuEntry]
    @ViewBuilder let label: Label
    @State private var anchor = NSView()

    var body: some View {
        Button {
            let menu = NSMenu(entries())
            menu.popUp(positioning: nil, at: NSPoint(x: 0, y: above ? anchor.bounds.height + menu.size.height + 4 : -4), in: anchor)
        } label: { label }
            .buttonStyle(style)
            .background(Anchor(view: anchor))
    }

    private struct Anchor: NSViewRepresentable {
        let view: NSView
        func makeNSView(context: Context) -> NSView { view }
        func updateNSView(_ view: NSView, context: Context) {}
    }
}

/// A question over the window.
@MainActor
enum Dialog {
    /// The menu bar's icon has a window too, which holds no sheet.
    @discardableResult static func show(_ alert: NSAlert) async -> NSApplication.ModalResponse {
        guard let window = NSApp.mainWindow ?? NSApp.windows.first(where: { $0.isVisible && $0.styleMask.contains(.titled) })
        else { return alert.runModal() }
        return await alert.beginSheetModal(for: window)
    }

    /// `safe` makes Cancel the answer to Return.
    static func ask(_ title: String, _ text: String = "", primary: String, cancel: String, safe: Bool = false,
                    accessory: NSView? = nil, set: ((NSButton) -> Void)? = nil) async -> Bool {
        let alert = NSAlert()
        alert.messageText = title
        alert.informativeText = text
        let yes = alert.addButton(withTitle: primary), no = alert.addButton(withTitle: cancel)
        no.keyEquivalent = safe ? "\r" : "\u{1b}"
        if safe {
            yes.keyEquivalent = ""
            // A button has one key, and Escape cancels too.
            let escape = NSButton(title: "", target: no, action: #selector(NSButton.performClick))
            (escape.keyEquivalent, escape.isBordered, escape.frame) = ("\u{1b}", false, .zero)
            escape.setAccessibilityElement(false)
            alert.window.contentView?.addSubview(escape)
        }
        alert.accessoryView = accessory
        set?(yes)
        if let accessory { alert.window.initialFirstResponder = accessory as? NSControl ?? accessory.subviews.first }
        return await show(alert) == .alertFirstButtonReturn
    }

    static func tell(_ title: String, _ text: String, close: String, accessory: NSView? = nil) async {
        let alert = NSAlert()
        (alert.messageText, alert.informativeText, alert.accessoryView) = (title, text, accessory)
        alert.addButton(withTitle: close)
        _ = await show(alert)
    }

    /// A text of any length, such as a release's notes.
    static func read(_ title: String, _ text: NSAttributedString, close: String) async {
        let scroll = NSTextView.scrollableTextView(), alert = NSAlert()
        scroll.frame = NSRect(x: 0, y: 0, width: 460, height: 300)
        if let view = scroll.documentView as? NSTextView {
            view.textStorage?.setAttributedString(text)
            view.isEditable = false
            view.textContainerInset = NSSize(width: 4, height: 8)
        }
        (alert.messageText, alert.accessoryView) = (title, scroll)
        alert.addButton(withTitle: close)
        _ = await show(alert)
    }

    /// A line of text, or nothing when it was cancelled. `usable` says whether the primary button takes what is typed,
    /// and `refused` why it does not.
    static func text(_ title: String, _ text: String = "", label: String, value: String = "", placeholder: String = "",
                     primary: String, cancel: String, refused: String = "",
                     usable: @escaping @Sendable (String) -> Bool = { _ in true }) async -> String? {
        let field = NSTextField(string: value)
        field.frame = NSRect(x: 0, y: 0, width: 260, height: 24)
        field.placeholderString = placeholder
        field.setAccessibilityLabel(label)
        let why = NSTextField(labelWithString: refused)
        why.textColor = .systemRed
        why.frame = NSRect(x: 0, y: 0, width: 260, height: 18)
        let both = NSView(frame: NSRect(x: 0, y: 0, width: 260, height: refused.isEmpty ? 24 : 46))
        field.frame.origin.y = both.frame.height - 24
        both.subviews = refused.isEmpty ? [field] : [field, why]
        var watching: NSObjectProtocol?
        defer { watching.map(NotificationCenter.default.removeObserver) }
        let said = text.isEmpty ? label : "\(text)\n\n\(label)"
        let yes = await ask(title, said, primary: primary, cancel: cancel, accessory: both) { button in
            let check = { @MainActor @Sendable [weak button] in
                let taken = usable(field.stringValue)
                button?.isEnabled = taken
                why.isHidden = taken || field.stringValue.trimmed.isEmpty
            }
            check()
            watching = NotificationCenter.default.addObserver(
                forName: NSControl.textDidChangeNotification, object: field, queue: .main
            ) { _ in MainActor.assumeIsolated { check() } }
        }
        return yes ? field.stringValue : nil
    }
}

/// Tells a screen reader that something is done.
@MainActor
func announce(_ text: String) {
    guard let window = NSApp.mainWindow else { return }
    NSAccessibility.post(element: window, notification: .announcementRequested,
                         userInfo: [.announcement: text, .priority: NSAccessibilityPriorityLevel.high.rawValue])
}
