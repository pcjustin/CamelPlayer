// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import Carbon.HIToolbox
import Observation
import SwiftUI

/// The hotkeys that work in every app (docs/Plan.md §8.4), and the recording of a new one.
@MainActor
@Observable
final class Hotkeys {
    enum Action: UInt32, CaseIterable {
        case playPause, previous, next, pauseAll

        var key: String {
            switch self {
            case .playPause: "Hotkey_PlayPause"
            case .previous: "Hotkey_Previous"
            case .next: "Hotkey_Next"
            case .pauseAll: "Hotkey_PauseAll"
            }
        }

        var command: Server.CommandKind {
            switch self {
            case .playPause: .TogglePause
            case .previous: .Previous
            case .next: .Next
            case .pauseAll: .PauseAll
            }
        }
    }

    /// Those that macOS or another app holds.
    private(set) var taken: Set<Action> = []
    private(set) var recording: Action?
    @ObservationIgnored private var pressed: ((Action) -> Void)?
    @ObservationIgnored private var wanted = camel.HotkeySettings()
    @ObservationIgnored private var registered: [EventHotKeyRef] = []
    @ObservationIgnored private var keys: Any?
    @ObservationIgnored private var leaving: NSObjectProtocol?

    func start(_ pressed: @escaping (Action) -> Void) {
        self.pressed = pressed
        var kind = EventTypeSpec(eventClass: OSType(kEventClassKeyboard), eventKind: UInt32(kEventHotKeyPressed))
        InstallEventHandler(GetApplicationEventTarget(), { _, event, context in
            var id = EventHotKeyID()
            GetEventParameter(event, EventParamName(kEventParamDirectObject), EventParamType(typeEventHotKeyID), nil,
                              MemoryLayout<EventHotKeyID>.size, nil, &id)
            let action = id.id, hotkeys = Unmanaged<Hotkeys>.fromOpaque(context!).takeUnretainedValue()
            MainActor.assumeIsolated { if let action = Action(rawValue: action) { hotkeys.pressed?(action) } }
            return noErr
        }, 1, &kind, Unmanaged.passRetained(self).toOpaque(), nil)
        register()
    }

    func take(_ settings: camel.HotkeySettings) {
        guard Action.allCases.contains(where: { settings[$0].key != wanted[$0].key || settings[$0].modifiers != wanted[$0].modifiers }) else { return }
        wanted = settings
        if recording == nil { register() }
    }

    private func register() {
        guard pressed != nil else { return }
        release()
        let system = Self.systemKeys()
        var taken: Set<Action> = []
        for action in Action.allCases {
            let hotkey = wanted[action]
            guard hotkey.key != 0 else { continue }
            var reference: EventHotKeyRef?
            let combination = hotkey.combination
            if let combination, !system.contains(combination),
               RegisterEventHotKey(combination.code, combination.modifiers, EventHotKeyID(signature: 0x43414D4C, id: action.rawValue),
                                   GetApplicationEventTarget(), OptionBits(kEventHotKeyExclusive), &reference) == noErr, let reference {
                registered.append(reference)
            } else { taken.insert(action) }
        }
        if taken != self.taken { self.taken = taken }
    }

    private func release() {
        registered.forEach { UnregisterEventHotKey($0) }
        registered = []
    }

    /// The combinations of System Settings › Keyboard, which macOS keeps to itself without refusing them.
    private static func systemKeys() -> Set<Combination> {
        var found: Unmanaged<CFArray>?
        guard CopySymbolicHotKeys(&found) == noErr, let list = found?.takeRetainedValue() as? [[String: Any]] else { return [] }
        return Set(list.compactMap { key in
            guard key[kHISymbolicHotKeyEnabled] as? Bool == true, let code = key[kHISymbolicHotKeyCode] as? Int,
                  let modifiers = key[kHISymbolicHotKeyModifiers] as? Int, code != 0xFFFF,
                  // With the fn key, which the arrows and the function keys always count as held.
                  modifiers & Int(kEventKeyModifierFnMask) == 0 || code >= kVK_F5
            else { return nil }
            return Combination(code: UInt32(code), modifiers: UInt32(modifiers) & UInt32(cmdKey | shiftKey | optionKey | controlKey))
        })
    }

    // MARK: Recording

    /// Takes the next combination pressed. The hotkeys are let go meanwhile, so that pressing one does not carry it out.
    func record(_ action: Action, _ done: @escaping (camel.Hotkey) -> Void) {
        stop()
        release()
        recording = action
        keys = NSEvent.addLocalMonitorForEvents(matching: [.keyDown, .leftMouseDown, .rightMouseDown]) { [weak self] event in
            MainActor.assumeIsolated { self?.hear(event, done) ?? false } ? nil : event
        }
        leaving = NotificationCenter.default.addObserver(forName: NSWindow.didResignKeyNotification, object: nil, queue: .main) {
            [weak self] _ in MainActor.assumeIsolated { self?.stop() }
        }
    }

    func stop() {
        guard recording != nil else { return }
        recording = nil
        keys.map(NSEvent.removeMonitor)
        leaving.map(NotificationCenter.default.removeObserver)
        (keys, leaving) = (nil, nil)
        register()
    }

    private func hear(_ event: NSEvent, _ done: (camel.Hotkey) -> Void) -> Bool {
        guard event.type == .keyDown else {
            stop()
            return false
        }
        if event.keyCode == kVK_Escape { stop() } else if let hotkey = camel.Hotkey(event) {
            stop()
            done(hotkey)
        }
        return true
    }
}

/// A hotkey as macOS registers it.
struct Combination: Hashable {
    var code: UInt32
    var modifiers: UInt32
}

extension camel.HotkeySettings {
    subscript(action: Hotkeys.Action) -> camel.Hotkey {
        get {
            switch action {
            case .playPause: playPause
            case .previous: previous
            case .next: next
            case .pauseAll: pauseAll
            }
        }
        set {
            switch action {
            case .playPause: playPause = newValue
            case .previous: previous = newValue
            case .next: next = newValue
            case .pauseAll: pauseAll = newValue
            }
        }
    }
}

extension camel.Hotkey {
    /// The settings' modifiers, macOS's of an event and of a hotkey, and their signs, in the order menus write them.
    private static let flags: [(UInt32, NSEvent.ModifierFlags, Int, String)] = [
        (2, .control, controlKey, "⌃"), (1, .option, optionKey, "⌥"), (4, .shift, shiftKey, "⇧"), (8, .command, cmdKey, "⌘"),
    ]

    /// Windows' code of each key, by its place on the keyboard.
    private static let codes: [Int: UInt32] = {
        var codes: [Int: UInt32] = [
            kVK_Delete: 0x08, kVK_Tab: 0x09, kVK_Return: 0x0D, kVK_Space: 0x20, kVK_PageUp: 0x21, kVK_PageDown: 0x22, kVK_End: 0x23,
            kVK_Home: 0x24, kVK_LeftArrow: 0x25, kVK_UpArrow: 0x26, kVK_RightArrow: 0x27, kVK_DownArrow: 0x28, kVK_ForwardDelete: 0x2E,
            kVK_Help: 0x2F, kVK_ANSI_KeypadMultiply: 0x6A, kVK_ANSI_KeypadPlus: 0x6B, kVK_ANSI_KeypadEnter: 0x6C,
            kVK_ANSI_KeypadMinus: 0x6D, kVK_ANSI_KeypadDecimal: 0x6E, kVK_ANSI_KeypadDivide: 0x6F, kVK_ANSI_KeypadClear: 0x90,
            kVK_ANSI_KeypadEquals: 0x92, kVK_ANSI_Semicolon: 0xBA, kVK_ANSI_Equal: 0xBB, kVK_ANSI_Comma: 0xBC, kVK_ANSI_Minus: 0xBD,
            kVK_ANSI_Period: 0xBE, kVK_ANSI_Slash: 0xBF, kVK_ANSI_Grave: 0xC0, kVK_ANSI_LeftBracket: 0xDB, kVK_ANSI_Backslash: 0xDC,
            kVK_ANSI_RightBracket: 0xDD, kVK_ANSI_Quote: 0xDE, kVK_ISO_Section: 0xE2,
        ]
        func run(from first: UInt32, _ keys: [Int]) { for (i, key) in keys.enumerated() { codes[key] = first + UInt32(i) } }
        run(from: 0x30, [kVK_ANSI_0, kVK_ANSI_1, kVK_ANSI_2, kVK_ANSI_3, kVK_ANSI_4, kVK_ANSI_5, kVK_ANSI_6, kVK_ANSI_7, kVK_ANSI_8,
                         kVK_ANSI_9])
        run(from: 0x41, [kVK_ANSI_A, kVK_ANSI_B, kVK_ANSI_C, kVK_ANSI_D, kVK_ANSI_E, kVK_ANSI_F, kVK_ANSI_G, kVK_ANSI_H, kVK_ANSI_I,
                         kVK_ANSI_J, kVK_ANSI_K, kVK_ANSI_L, kVK_ANSI_M, kVK_ANSI_N, kVK_ANSI_O, kVK_ANSI_P, kVK_ANSI_Q, kVK_ANSI_R,
                         kVK_ANSI_S, kVK_ANSI_T, kVK_ANSI_U, kVK_ANSI_V, kVK_ANSI_W, kVK_ANSI_X, kVK_ANSI_Y, kVK_ANSI_Z])
        run(from: 0x60, [kVK_ANSI_Keypad0, kVK_ANSI_Keypad1, kVK_ANSI_Keypad2, kVK_ANSI_Keypad3, kVK_ANSI_Keypad4, kVK_ANSI_Keypad5,
                         kVK_ANSI_Keypad6, kVK_ANSI_Keypad7, kVK_ANSI_Keypad8, kVK_ANSI_Keypad9])
        run(from: 0x70, [kVK_F1, kVK_F2, kVK_F3, kVK_F4, kVK_F5, kVK_F6, kVK_F7, kVK_F8, kVK_F9, kVK_F10, kVK_F11, kVK_F12, kVK_F13,
                         kVK_F14, kVK_F15, kVK_F16, kVK_F17, kVK_F18, kVK_F19, kVK_F20])
        return codes
    }()

    /// Nothing without ⌃, ⌥ or ⌘, as the key could no longer be typed in any app.
    init?(_ event: NSEvent) {
        guard !event.modifierFlags.isDisjoint(with: [.control, .option, .command]), let key = Self.codes[Int(event.keyCode)] else { return nil }
        self.init(modifiers: Self.flags.reduce(0) { event.modifierFlags.contains($1.1) ? $0 | $1.0 : $0 }, key: key)
    }

    var combination: Combination? {
        guard let code = Self.codes.first(where: { $0.value == key })?.key else { return nil }
        return Combination(code: UInt32(code), modifiers: UInt32(Self.flags.reduce(0) { modifiers & $1.0 != 0 ? $0 | $1.2 : $0 }))
    }

    /// "⌥⌘↓"; empty for no hotkey.
    @MainActor var described: String {
        guard let combination else { return "" }
        return Self.flags.reduce("") { modifiers & $1.0 != 0 ? $0 + $1.3 : $0 } + Self.name(Int(combination.code))
    }

    @MainActor private static func name(_ code: Int) -> String {
        let signs = [
            kVK_Delete: "⌫", kVK_Tab: "⇥", kVK_Return: "↩", kVK_Space: "Space", kVK_PageUp: "⇞", kVK_PageDown: "⇟", kVK_End: "↘",
            kVK_Home: "↖", kVK_LeftArrow: "←", kVK_UpArrow: "↑", kVK_RightArrow: "→", kVK_DownArrow: "↓", kVK_ForwardDelete: "⌦",
            kVK_Help: "Help", kVK_ANSI_KeypadEnter: "⌤", kVK_ANSI_KeypadClear: "⌧",
        ]
        if let sign = signs[code] { return sign }
        if let key = codes[code], (0x70...0x83).contains(key) { return "F\(key - 0x6F)" }
        // As the keyboard in use has it.
        let keyboard = TISCopyCurrentASCIICapableKeyboardLayoutInputSource().takeRetainedValue()
        guard let layout = TISGetInputSourceProperty(keyboard, kTISPropertyUnicodeKeyLayoutData) else { return "" }
        let data = Unmanaged<CFData>.fromOpaque(layout).takeUnretainedValue() as Data
        var dead: UInt32 = 0, length = 0, text = [UniChar](repeating: 0, count: 4)
        data.withUnsafeBytes { bytes in
            _ = UCKeyTranslate(bytes.bindMemory(to: UCKeyboardLayout.self).baseAddress, UInt16(code), UInt16(kUCKeyActionDisplay), 0,
                               UInt32(LMGetKbdType()), OptionBits(kUCKeyTranslateNoDeadKeysMask), &dead, text.count, &length, &text)
        }
        return String(utf16CodeUnits: text, count: length).uppercased()
    }
}

/// The hotkeys of every app and the keys of the window.
struct HotkeySettings: View {
    let model: AppModel
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words
        Text(words("Settings_HotkeysText.Text")).fixedSize(horizontal: false, vertical: true)
        ForEach(Hotkeys.Action.allCases, id: \.self) { action in
            let name = words(action.key), current = model.settings.hotkeys[action].described
            let shown = model.hotkeys.recording == action ? words("Hotkey_Press") : current.isEmpty ? words("Hotkey_None") : current
            HStack(spacing: 12) {
                Text(name).frame(width: 160, alignment: .leading)
                Button { model.hotkeys.record(action) { keep($0, action) } } label: { Text(shown).frame(width: 196) }
                    .accessibilityLabel(words("Hotkey_Named", name, shown))
                Button(words("Hotkey_Clear")) { keep(camel.Hotkey(), action) }
                    .accessibilityLabel(words("Hotkey_ClearNamed", name)).disabled(current.isEmpty)
                if model.hotkeys.taken.contains(action) {
                    Text(words("Hotkey_Taken")).foregroundStyle(look.color(.systemFillColorCaution)).fixedSize(horizontal: false, vertical: true)
                }
            }
        }
        .buttonStyle(FilledButtonStyle())
        Button(words("Settings_HotkeysDefaults.Content")) { model.change { $0.hotkeys = camel.HotkeySettings() } }
            .buttonStyle(FilledButtonStyle())
        GroupHeader(words("Settings_WindowKeys.Text"))
        Text(words("Settings_WindowKeysText.Text")).fixedSize(horizontal: false, vertical: true)
    }

    private func keep(_ hotkey: camel.Hotkey, _ action: Hotkeys.Action) { model.change { $0.hotkeys[action] = hotkey } }
}
