// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit

/// The window's keys that a text field or an input method must be asked about first, as Windows does before its controls
/// see a key: Space, and the playback keys with ⌘, which in a text move the insertion point.
enum WindowKey: Equatable {
    case pass, toText, playPause, back, escape

    static func of(_ event: NSEvent, editing: Bool, controlFocused: Bool) -> WindowKey {
        if event.type == .otherMouseDown { return event.buttonNumber == 3 ? .back : .pass }
        let modifiers = event.modifierFlags.intersection([.command, .shift, .option, .control])
        let arrow = event.specialKey == .leftArrow || event.specialKey == .rightArrow
        if editing { return arrow && modifiers.contains(.command) ? .toText : .pass }
        if event.keyCode == 53 && modifiers.isEmpty { return .escape }
        // A control reached by the keyboard takes Space as its own press.
        return event.keyCode == 49 && modifiers.isEmpty && !controlFocused ? .playPause : .pass
    }
}

@MainActor
final class WindowKeys {
    private var monitor: Any?

    init(_ model: AppModel) {
        monitor = NSEvent.addLocalMonitorForEvents(matching: [.keyDown, .otherMouseDown]) { [weak model] event in
            let handled = MainActor.assumeIsolated { model.map { Self.handle(event, $0) } ?? false }
            return handled ? nil : event
        }
    }

    private static func handle(_ event: NSEvent, _ model: AppModel) -> Bool {
        guard let window = event.window, window.identifier?.rawValue.hasPrefix(CamelPlayerWindow.id) == true,
              window.attachedSheet == nil
        else { return false }
        let text = window.firstResponder as? NSText
        let focused = NSApp.isFullKeyboardAccessEnabled && window.firstResponder !== window
        if model.nowPlaying == .FullScreen { model.stirs += 1 }
        switch WindowKey.of(event, editing: text != nil, controlFocused: focused) {
        case .pass: return false
        case .toText: text?.keyDown(with: event)
        case .playPause: if !event.isARepeat { model.submit(.TogglePause) }
        case .back:
            guard model.canGoBack else { return false }
            model.goBack()
        case .escape: return model.leaveNowPlaying()
        }
        return true
    }
}
