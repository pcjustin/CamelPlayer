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
    private var menuBar: MenuBar?
    private var asking = false
    private var confirmed = false

    func applicationDidFinishLaunching(_ notification: Notification) {
        // Two copies in different folders would share one library, so the one already running comes forward instead.
        let running = NSRunningApplication.runningApplications(withBundleIdentifier: Bundle.main.bundleIdentifier ?? "")
        if let other = running.first(where: { $0 != .current }) {
            // Opened rather than activated, so that it shows a window closed to the menu bar.
            if let app = other.bundleURL { try? Process.run(URL(filePath: "/usr/bin/open"), arguments: [app.path]).waitUntilExit() }
            exit(0)
        }
        waitForTheData()
        model.followTheMac()
        keys = WindowKeys(model)
        let menuBar = MenuBar(model)
        self.menuBar = menuBar
        model.showWindow = { menuBar.show() }
        let launch = NSAppleEventManager.shared().currentAppleEvent
        if launch?.paramDescriptor(forKeyword: keyAEPropData)?.enumCodeValue == keyAELaunchedAsLogInItem { menuBar.startHidden() } else { menuBar.show() }
        model.media = MediaControls(model)
        model.hotkeys.start { [model] in model.submit($0.command) }
        Task {
            Bridge.signalStarting() // before the data is opened, and perhaps migrated
            await model.settleData()
            await model.open()
            if case .failed = model.opening { menuBar.show() }
        }
    }

    /// A data folder moved to a drive not connected is waited for rather than made again empty.
    private func waitForTheData() {
        while String(Bridge.dataFolder()).isEmpty {
            let words = model.words, chosen = String(Bridge.dataFolderChosen())
            let alert = NSAlert()
            alert.alertStyle = .warning
            alert.messageText = words("Error_DataFolderMissingTitle")
            alert.informativeText = chosen.isEmpty ? words("Error_NoDataFolder") : words("Error_DataFolderMissing", chosen)
            if !chosen.isEmpty { alert.addButton(withTitle: words("Error_LibraryRetry")) }
            alert.addButton(withTitle: words("Error_LibraryClose"))
            NSApp.activate()
            let answer = alert.runModal()
            if chosen.isEmpty || answer != .alertFirstButtonReturn { exit(1) }
        }
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { false }

    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows: Bool) -> Bool {
        menuBar?.show()
        return false
    }

    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        // Half a copy of the data would be left otherwise.
        if !model.movingTo.isEmpty { return .terminateCancel }
        // The Mac logging out or shutting down says why it quits the app, and is not held up.
        let loggingOut = NSAppleEventManager.shared().currentAppleEvent?.attributeDescriptor(forKeyword: kAEQuitReason) != nil
        if !confirmed, !loggingOut, !model.quits, !model.zonesStopping.isEmpty || model.link?.connected.isEmpty == false {
            if !asking { Task { await askToQuit() } }
            return .terminateCancel
        }
        Task {
            await model.close()
            Bridge.logStopped()
            if model.restarts { startAgain() }
            sender.reply(toApplicationShouldTerminate: true)
        }
        return .terminateLater
    }

    /// Names the zones playing and the Control points cut off, and quits once confirmed.
    private func askToQuit() async {
        asking = true
        defer { asking = false }
        menuBar?.show()
        // The window comes forward from the main queue.
        await withCheckedContinuation { done in DispatchQueue.main.async { done.resume() } }
        let words = model.words
        let text = [("Exit_ZonesPlaying", model.zonesStopping), ("Exit_ControlPoints", model.link?.connected ?? [])]
            .filter { !$0.1.isEmpty }.map { words($0.0, $0.1.joined(separator: "\n")) }.joined(separator: "\n\n")
        confirmed = await Dialog.ask(words("Exit_Title"), text, primary: words("Exit_Confirm"),
                                     cancel: words("Reset_Cancel"), safe: true)
        if confirmed { NSApp.perform(#selector(NSApplication.terminate(_:)), with: nil, afterDelay: 0) }
    }

    /// Opens the app once this one has quit, as two would share the data.
    private func startAgain() {
        let shell = Process()
        shell.executableURL = URL(filePath: "/bin/sh")
        shell.arguments = ["-c", """
            while kill -0 "$0" 2>/dev/null; do sleep 0.1; done
            set -- "$1"
            if [ -n "$CAMELPLAYER_DATA" ]; then set -- --env "CAMELPLAYER_DATA=$CAMELPLAYER_DATA" "$@"; fi
            if [ -n "$CAMELPLAYER_KEY" ]; then set -- --env "CAMELPLAYER_KEY=$CAMELPLAYER_KEY" "$@"; fi
            exec open "$@"
            """, "\(ProcessInfo.processInfo.processIdentifier)", Bundle.main.bundlePath]
        try? shell.run()
    }
}

private struct PlayerCommands: Commands {
    let model: AppModel
    @Environment(\.openWindow) private var openWindow

    var body: some Commands {
        // The commands are there before any window is.
        let _ = model.openWindow = { openWindow(id: CamelPlayerWindow.id) }
        let words = model.words
        // Not while the guide is open, nor before there is a Server.
        let ready = model.opening == .open && !model.guideShown
        CommandGroup(replacing: .newItem) {}
        CommandGroup(replacing: .help) { Link(words("Settings_AboutGitHub.Content"), destination: projectPage) }
        CommandMenu(words("Settings_Playback.Text")) {
            Button(words("Mac_PlayPause")) { model.submit(.TogglePause) }.disabled(!ready)
            Button(words("Tip_Next")) { model.submit(.Next) }.keyboardShortcut(.rightArrow).disabled(!ready)
            Button(words("Tip_Previous")) { model.submit(.Previous) }.keyboardShortcut(.leftArrow).disabled(!ready)
            Divider()
            Button(words("Mac_Forward10")) { model.skip(forward: true) }
                .keyboardShortcut(.rightArrow, modifiers: [.command, .shift]).disabled(!ready)
            Button(words("Mac_Back10")) { model.skip(forward: false) }
                .keyboardShortcut(.leftArrow, modifiers: [.command, .shift]).disabled(!ready)
            Divider()
            Button(words("Tip_Stop")) { model.submit(.Stop) }.disabled(!ready)
            Menu(words("Sleep_Menu.Text")) {
                ForEach(Array(model.sleepMenu(other: true).enumerated()), id: \.offset) { _, entry in
                    if let act = entry.action { Button(entry.title, action: act).disabled(!entry.enabled) } else { Divider() }
                }
            }
            .disabled(!ready || !model.serves("sleepTimer"))
        }
        CommandMenu(words("Mac_Go")) {
            Button(words("Mac_Back")) { model.goBack() }.keyboardShortcut("[").disabled(!model.canGoBack)
            Button(words("Search_Box.PlaceholderText")) { model.askSearch() }.keyboardShortcut("f").disabled(!ready)
            Button(words("Mac_GoToPlaying")) { model.goToPlaying() }.keyboardShortcut("l").disabled(!ready || model.playing.file == 0)
            Divider()
            Button(words(model.nowPlaying == .Closed ? "NowPlaying_Show" : "NowPlaying_Hide")) { model.toggleNowPlaying() }.disabled(!ready)
            Button(words("Mac_NowPlayingFullScreen")) { model.toggleFullScreen() }
                .keyboardShortcut("f", modifiers: [.command, .shift]).disabled(!ready)
        }
    }
}
