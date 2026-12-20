// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import ServiceManagement
import SwiftUI

/// CamelPlayer in the menu bar, in place of Windows' notification area, and the window closed to it
/// (docs/Plan.md §8.4).
@MainActor
final class MenuBar: NSObject, NSWindowDelegate {
    private let model: AppModel
    private let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
    private weak var window: NSWindow?
    /// SwiftUI's own, which still hears all but the closing.
    private nonisolated(unsafe) weak var before: (any NSWindowDelegate)?
    private var watching: NSObjectProtocol?
    private(set) var hidden = false

    init(_ model: AppModel) {
        self.model = model
        super.init()
        guard let button = item.button else { return }
        button.image = Self.horn()
        button.toolTip = "CamelPlayer"
        button.setAccessibilityLabel("CamelPlayer")
        (button.target, button.action) = (self, #selector(clicked))
        button.sendAction(on: [.leftMouseUp, .rightMouseUp])
        watching = NotificationCenter.default.addObserver(forName: NSWindow.willCloseNotification, object: nil, queue: .main) { [weak self] _ in
            // Once that window has gone.
            Task { @MainActor in self?.leaveDock() }
        }
    }

    /// Closing the window is answered here from its first showing on.
    private func findWindow() {
        guard window == nil, let found = NSApp.windows.first(where: { $0.identifier?.rawValue.hasPrefix(CamelPlayerWindow.id) == true })
        else { return }
        window = found
        before = found.delegate
        found.delegate = self
    }

    @objc private func clicked() {
        guard let event = NSApp.currentEvent, event.type == .rightMouseUp || event.modifierFlags.contains(.control) else { return show() }
        guard let button = item.button else { return }
        NSMenu(entries()).popUp(positioning: nil, at: NSPoint(x: 0, y: button.bounds.maxY + 4), in: button)
    }

    private func entries() -> [MenuEntry] {
        let model = model, words = model.words, ready = model.opening == .open, playing = model.shown.playback.state == .Playing
        return [
            MenuEntry(title: words("Tray_Open")) { self.show() }, .separator,
            MenuEntry(title: words(playing ? "Tip_Pause" : "Tip_Play"), enabled: ready) { model.submit(.TogglePause) },
            MenuEntry(title: words("Zone_PauseAll"), enabled: !model.zonesPlaying.isEmpty) { model.submit(.PauseAll) },
            MenuEntry(title: words("Sleep_Menu.Text"), enabled: ready && model.serves("sleepTimer"), children: model.sleepMenu(other: false)), .separator,
            MenuEntry(title: words("Tray_Exit")) { NSApp.terminate(nil) },
        ]
    }

    func show() {
        hidden = false
        NSApp.setActivationPolicy(.regular)
        findWindow()
        // There is none yet after a start at login, or one that follows a crash while closed to the menu bar.
        if window == nil { model.openWindow?() }
        // macOS does not bring an app forward before it is back in the Dock.
        DispatchQueue.main.async { [self] in
            findWindow()
            if window?.isMiniaturized == true { window?.deminiaturize(nil) }
            window?.makeKeyAndOrderFront(nil)
            NSApp.activate(ignoringOtherApps: true)
        }
    }

    /// Leaves the window closed as the app was opened at login.
    func startHidden() {
        hidden = true
        findWindow()
        window?.orderOut(nil)
        leaveDock()
    }

    func windowShouldClose(_ sender: NSWindow) -> Bool {
        if sender.styleMask.contains(.fullScreen) {
            // A window hidden there would leave its empty space behind.
            NotificationCenter.default.addObserver(self, selector: #selector(leftFullScreen),
                                                   name: NSWindow.didExitFullScreenNotification, object: sender)
            sender.toggleFullScreen(nil)
        } else { closed() }
        return false
    }

    @objc private func leftFullScreen() {
        NotificationCenter.default.removeObserver(self, name: NSWindow.didExitFullScreenNotification, object: nil)
        closed()
    }

    private func closed() {
        guard model.opening == .open, model.settings.closeAction == .Tray else { return NSApp.terminate(nil) }
        hidden = true
        window?.orderOut(nil)
        leaveDock()
        // The music here pauses, unless other computers may control this one: it then plays on, as a Server.
        let pauses = !model.elsewhere && !model.settings.allowControl
        if pauses, model.shown.playback.state == .Playing { model.submit(.Pause) }
        if !model.settings.trayNoticeShown {
            tell(model.words("Tray_NoticeTitle"), model.words(pauses ? "Tray_NoticeText" : "Tray_NoticePlaysOn"))
            model.change { $0.trayNoticeShown = true }
        }
    }

    /// In the menu bar alone once no window is left.
    private func leaveDock() {
        guard hidden, !NSApp.windows.contains(where: { $0.isVisible && $0.styleMask.contains(.titled) }) else { return }
        NSApp.setActivationPolicy(.accessory)
    }

    private func tell(_ title: String, _ text: String) {
        guard let button = item.button else { return }
        let popover = NSPopover()
        popover.behavior = .transient
        popover.contentViewController = NSHostingController(rootView: VStack(alignment: .leading, spacing: 6) {
            Text(title).font(.headline)
            Text(text).fixedSize(horizontal: false, vertical: true)
        }.padding(16).frame(width: 320, alignment: .leading))
        popover.show(relativeTo: button.bounds, of: button, preferredEdge: .minY)
    }

    /// The logo's dark lines, which the menu bar tints; at that size they would fade, so they are drawn darker.
    private static func horn() -> NSImage? {
        guard let logo = NSApp.applicationIconImage.cgImage(forProposedRect: nil, context: nil, hints: [.ctm: AffineTransform(scale: 16)]),
              let grey = CGContext(data: nil, width: 66, height: 40, bitsPerComponent: 8, bytesPerRow: 66,
                                   space: CGColorSpaceCreateDeviceGray(), bitmapInfo: CGImageAlphaInfo.none.rawValue)
        else { return nil }
        grey.setFillColor(gray: 1, alpha: 1)
        grey.fill(CGRect(x: 0, y: 0, width: 66, height: 40))
        grey.interpolationQuality = .high
        // The horn's part of a picture 1024 wide.
        let scale = 66.0 / 816
        grey.draw(logo, in: CGRect(x: -90 * scale, y: -254 * scale, width: 1024 * scale, height: 1024 * scale))
        if let pixels = grey.data?.assumingMemoryBound(to: UInt8.self) {
            for i in 0..<66 * 40 { pixels[i] = UInt8(min(max(Int(pixels[i]) * 22 / 10 - 255, 0), 255)) }
        }
        guard let pixels = grey.makeImage()?.dataProvider,
              let mask = CGImage(maskWidth: 66, height: 40, bitsPerComponent: 8, bitsPerPixel: 8, bytesPerRow: 66, provider: pixels,
                                 decode: nil, shouldInterpolate: true)
        else { return nil }
        let size = NSSize(width: 22, height: 22 * 40.0 / 66)
        let image = NSImage(size: size, flipped: false) { rect in
            NSGraphicsContext.current?.cgContext.clip(to: rect, mask: mask)
            NSColor.black.setFill()
            rect.fill()
            return true
        }
        image.isTemplate = true
        return image
    }

    // MARK: SwiftUI's delegate

    nonisolated override func responds(to selector: Selector!) -> Bool {
        super.responds(to: selector) || before?.responds(to: selector) == true
    }

    nonisolated override func forwardingTarget(for selector: Selector!) -> Any? { before }
}

extension AppModel {
    /// The zones playing now, by the names the zone picker shows.
    var zonesPlaying: [String] {
        let zones = Zones(shown, words)
        return zones.all.filter { $0.playback.state == .Playing }.map(zones.name)
    }
}

/// CamelPlayer among the Mac's login items.
struct LoginSettings: View {
    let words: Words
    /// Allowing control asked whether to open at login.
    let asked: Bool
    @State private var status = SMAppService.mainApp.status
    @State private var failed = false

    var body: some View {
        // Turned off in System Settings, which CamelPlayer then leaves.
        let refused = status == .requiresApproval
        VStack(alignment: .leading, spacing: 6) {
            Switch(name: words("Settings_StartWithWindows.Header"), text: words("Settings_StartWithWindows.OnContent"),
                   on: Binding { status == .enabled } set: { on in
                let login = SMAppService.mainApp
                do { try on ? login.register() : login.unregister() } catch { Bridge.logLine(std.string("login item: \(error)")) }
                status = login.status
                failed = on != (status == .enabled) && status != .requiresApproval
            }).disabled(refused)
            if refused { Note(words("Settings_StartWithWindowsDisabled.Text")) }
            if failed { Note(words("Settings_StartWithWindowsFailed.Text")) }
        }
        .onChange(of: asked) { status = SMAppService.mainApp.status }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
            status = SMAppService.mainApp.status
        }
    }

    static func turnOff() { try? SMAppService.mainApp.unregister() }
}
