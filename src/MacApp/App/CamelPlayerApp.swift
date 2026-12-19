// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI

@main
struct CamelPlayerApp: App {
    @NSApplicationDelegateAdaptor private var program: Program

    var body: some Scene {
        Window("CamelPlayer", id: CamelPlayerWindow.id) { MainView(model: program.model) }
            .windowStyle(.hiddenTitleBar)
            .defaultSize(width: 1180, height: 780)
            .commands { PlayerCommands(model: program.model) }
        Settings { SettingsView(model: program.model) }
            .windowResizability(.contentMinSize)
            .defaultSize(width: 880, height: 760)
    }
}

@MainActor
final class Program: NSObject, NSApplicationDelegate {
    let model = AppModel()
    private var keys: WindowKeys?

    func applicationDidFinishLaunching(_ notification: Notification) {
        // Two copies in different folders would share one library, so the one already running comes forward instead.
        let running = NSRunningApplication.runningApplications(withBundleIdentifier: Bundle.main.bundleIdentifier ?? "")
        if let other = running.first(where: { $0 != .current }) {
            other.activate()
            exit(0)
        }
        model.followTheMac()
        keys = WindowKeys(model)
        Task {
            await model.settleData()
            await model.open()
        }
    }

    /// The music plays on without its window, which the Dock opens again.
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { false }

    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        // Half a copy of the data would be left otherwise.
        if !model.movingTo.isEmpty { return .terminateCancel }
        Task {
            await model.close()
            Bridge.logStopped()
            if model.restarts { startAgain() }
            sender.reply(toApplicationShouldTerminate: true)
        }
        return .terminateLater
    }

    /// Opens the app once this one has quit, as two would share the data.
    private func startAgain() {
        let shell = Process()
        shell.executableURL = URL(filePath: "/bin/sh")
        shell.arguments = ["-c", """
            while kill -0 "$0" 2>/dev/null; do sleep 0.1; done
            if [ -n "$CAMELPLAYER_DATA" ]; then exec open --env "CAMELPLAYER_DATA=$CAMELPLAYER_DATA" "$1"; fi
            exec open "$1"
            """, "\(ProcessInfo.processInfo.processIdentifier)", Bundle.main.bundlePath]
        try? shell.run()
    }
}

private struct PlayerCommands: Commands {
    let model: AppModel

    var body: some Commands {
        let words = model.words
        // Not while the guide is open, nor before there is a Server.
        let ready = model.opening == .open && !model.guideShown
        CommandGroup(replacing: .newItem) {}
        CommandMenu(words("Settings_Playback.Text")) {
            Button(words("Mac_PlayPause")) { model.submit(.TogglePause) }.disabled(!ready)
            Button(words("Tip_Next")) { model.submit(.Next) }.keyboardShortcut(.rightArrow).disabled(!ready)
            Button(words("Tip_Previous")) { model.submit(.Previous) }.keyboardShortcut(.leftArrow).disabled(!ready)
            Divider()
            Button(words("Mac_Forward10")) { model.skip(forward: true) }
                .keyboardShortcut(.rightArrow, modifiers: [.command, .shift]).disabled(!ready)
            Button(words("Mac_Back10")) { model.skip(forward: false) }
                .keyboardShortcut(.leftArrow, modifiers: [.command, .shift]).disabled(!ready)
        }
        CommandMenu(words("Mac_Go")) {
            Button(words("Mac_Back")) { model.goBack() }.keyboardShortcut("[").disabled(!model.trail.canGoBack)
            Button(words("Search_Box.PlaceholderText")) { model.askSearch() }.keyboardShortcut("f").disabled(!ready)
            Button(words("Mac_GoToPlaying")) { model.goToPlaying() }.keyboardShortcut("l").disabled(!ready || model.playing.file == 0)
        }
    }
}
