// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import Observation

struct Suggestion: Identifiable, Equatable {
    enum Target: Equatable {
        case track(path: String)
        case album(Int64)
        case artist
        case all
    }

    let id: Int
    let target: Target
    let title: String
    var subtitle = ""
    var group = ""
}

/// What the window shows and does, over the Server's link.
@MainActor
@Observable
final class AppModel {
    enum Opening: Equatable { case waiting, failed(ServerFault), open }

    private(set) var opening = Opening.waiting
    /// The window's own copy, which a change is made in at once; the Server's takes its place as it tells of one.
    private(set) var settings = Server.SettingsDto()
    private(set) var look = Look(theme: .light, accent: Look.systemAccent)
    private(set) var words = Words()
    private(set) var recovery = ""
    private(set) var devices = Server.DeviceCatalog()
    private(set) var roots: [Server.LibraryRootInfo] = []
    private(set) var suggestions: [Suggestion] = []
    private(set) var trail = Trail()
    /// The Server as it last told of itself, its positions aside, which the clock has.
    private(set) var shown = Server.Snapshot()
    private(set) var track = BarTrack()
    private(set) var credit: [CreditPart] = []
    /// The waveform of the track open; empty until it is made, and while stopped.
    private(set) var peaks: [UInt8] = []
    var playing = Playing()
    private(set) var playlists: [Server.PlaylistSummary] = []
    var notice: Notice?
    /// The playlist just created, whose name is offered for another.
    var renaming: Int64?
    var merging: Merging?
    var grouping: Grouping?
    /// Raised after a change to the library, for the page shown to read itself again at once.
    var reloads = 0
    /// The playing track to show on its album's page.
    var sought: Int64 = 0
    var reveal = Reveal()
    /// The columns as a divider being dragged has them.
    var dragged: Columns?
    var paneOpen = true
    var listening = ListeningChoice()
    /// Set through showNowPlaying, which has the window follow.
    var nowPlaying = ui.NowPlayingState.Closed
    /// Raised as the pointer moves or a key is pressed in the full screen.
    var stirs = 0
    var smartOpen = false
    var guideShown = false
    /// What the guide leaves to be done once it has closed.
    @ObservationIgnored var afterGuide: (() -> Void)?
    /// The CamelPlayer to control being chosen over the main window.
    var pairing: PairAsk?
    /// The card of the settings window to show as it opens.
    var settingsAsked: SettingsSection?
    /// The output whose settings are open, or to open with the settings window.
    var outputAsked: EditedOutput?
    /// The folder the data is being moved to, before the Server opens.
    private(set) var movingTo = ""
    /// CamelPlayer starts again once it has quit.
    @ObservationIgnored private(set) var restarts = false
    /// Quitting was already agreed to.
    @ObservationIgnored private(set) var quits = false
    var searchText = ""
    /// Raised to put the keyboard in the search field.
    private(set) var searchAsked = 0

    /// The last play of a folder; only it adds the folders after it to the queue.
    @ObservationIgnored var folderPlay = 0
    @ObservationIgnored private(set) var link: ServerLink?
    let artwork = Artwork()
    let position = ListPosition()
    let time = PlayClock()
    let alerts = Alerts()
    let queue = PlayQueue()
    let hotkeys = Hotkeys()
    let fileDetails = FileDetailsWindow()
    @ObservationIgnored private(set) lazy var updates = Updates(self)
    @ObservationIgnored private(set) lazy var computers = Computers(self)
    @ObservationIgnored var media: MediaControls?
    /// Brings the window forward, also from the menu bar.
    @ObservationIgnored var showWindow: (() -> Void)?
    @ObservationIgnored var openWindow: (() -> Void)?
    @ObservationIgnored private var searching: Task<Void, Never>?
    @ObservationIgnored private var following: Task<Void, Never>?
    @ObservationIgnored private var peaksOf = ""
    @ObservationIgnored private var sending: Task<Void, Never>?
    @ObservationIgnored private var appearance: NSKeyValueObservation?
    @ObservationIgnored private var accent: NSObjectProtocol?

    /// Follows the Mac's appearance and accent from now on.
    func followTheMac() {
        appearance = NSApp.observe(\.effectiveAppearance) { [weak self] _, _ in
            MainActor.assumeIsolated { self?.updateLook() }
        }
        accent = NotificationCenter.default.addObserver(
            forName: NSColor.systemColorsDidChangeNotification, object: nil, queue: .main
        ) { [weak self] _ in MainActor.assumeIsolated { self?.updateLook() } }
        // Before the Server opens, so that the first window and what stops it have the chosen colors and language.
        settings = Bridge.ownSettings()
        updateWords()
        updateLook()
    }

    func open() async {
        guard link == nil else { return }
        opening = .waiting
        do {
            let link = try await ServerLink.open()
            self.link = link
            artwork.link = link
            link.changed = { [weak self] in self?.take() }
            link.heard = { [weak self] in if let self { alerts.hear($0.playback, words) } }
            link.updated = { [weak self] in self?.quit() }
            link.tellDiscord(words)
            take()
            following = Task { [weak self] in await self?.follow() }
            recovery = recoveryText(link.dataRecovery)
            opening = .open
            await readRoots()
            await readPlaylists()
            // Only a new installation sees the guide by itself: never finished or skipped, and no folder yet.
            guideShown = !settings.firstRunDone && roots.isEmpty
            updates.start()
        } catch {
            let fault = error as? ServerFault ?? .other(error.localizedDescription)
            switch fault {
            case .unreached, .notPaired, .serverTooOld, .thisTooOld:
                settings = Bridge.ownSettings()
                computers.sought = String(settings.controlled.name)
                updates.startedAlone()
                // Another CamelPlayer may be controlled instead.
                await computers.find()
            default: break
            }
            fail(fault)
        }
    }

    func fail(_ fault: ServerFault) { opening = .failed(fault) }

    /// Carries out what the last run left to do with the data, before the Server opens it.
    func settleData() async {
        let data = String(Bridge.dataFolder()), to = String(Bridge.moveLeft(std.string(data)))
        var lines: [std.string] = []
        if !to.isEmpty {
            movingTo = to
            let done = await Task.detached { Handed(value: Bridge.moveData(std.string(data), std.string(to))) }.value.value
            movingTo = ""
            lines.append(done.log)
            if !done.failure.empty() {
                await Dialog.tell("CamelPlayer", words("Move_Failed", to, words(String(done.failure))), close: words("Move_Close"))
            }
        }
        lines.append(Bridge.carryOutReset(Bridge.dataFolder()))
        Bridge.startLogs()
        for line in lines where !line.empty() { Bridge.logLine(line) }
    }

    func restart() {
        restarts = true
        quit()
    }

    func quit() {
        quits = true
        // An open sheet, such as a release's notes on the Settings window, holds the quit back.
        for window in NSApp.windows { if let sheet = window.attachedSheet { window.endSheet(sheet) } }
        // From the run loop: quitting waits for close(), which a task of the main actor would hold up.
        NSApp.perform(#selector(NSApplication.terminate(_:)), with: nil, afterDelay: 0)
    }

    func close() async {
        searching?.cancel()
        following?.cancel()
        if sending != nil { sendSettings() }
        await link?.close()
        link = nil
    }

    // MARK: Settings

    func change(_ edit: (inout Server.SettingsDto) -> Void) {
        edit(&settings)
        updateLook()
        updateWords()
        hotkeys.take(settings.hotkeys)
        sendSettings()
    }

    /// For what is being dragged: shown at once, sent at most every 100 ms.
    func changeSoon(_ edit: (inout Server.SettingsDto) -> Void) {
        edit(&settings)
        guard sending == nil else { return }
        sending = Task {
            try? await Task.sleep(for: .milliseconds(100))
            if !Task.isCancelled { sendSettings() }
        }
    }

    private func sendSettings() {
        sending?.cancel()
        sending = nil
        submit(settings)
    }

    /// `reset` has the other devices told who reset the playback.
    func resetPlayback() {
        sending?.cancel()
        sending = nil
        settings = Bridge.playbackReset(settings)
        submit(settings, reset: true)
    }

    private func submit(_ settings: Server.SettingsDto, reset: Bool = false) {
        var command = Server.Command()
        command.kind = .ApplySettings
        command.settings = .init(settings)
        command.reset = reset
        submit(command)
    }

    func chooseOutput(_ backend: camel.Backend, _ id: String) {
        change { $0 = Bridge.withOutput($0, backend, std.string(id), devices) }
    }

    private func take() {
        guard let snapshot = link?.snapshot else { return }
        if sending == nil { settings = snapshot.settings }
        shown = snapshot
        if let grouping, zone(grouping.id) == nil { self.grouping = nil }
        if devices.revision != snapshot.devices.revision { devices = snapshot.devices }
        let track = Bridge.playingTrack(snapshot)
        let next = Playing(file: track.file, album: track.album, paused: track.paused, albumTitle: String(track.albumTitle),
                           folders: track.file == playing.file ? playing.folders : [])
        if next.file != playing.file, next.file != 0 { readFolders(next.file) }
        if next != playing { playing = next }
        updateLook()
        updateWords()
        time.take(snapshot)
        alerts.take(snapshot, words)
        queue.take(snapshot)
        computers.take(snapshot)
        let now = BarTrack(snapshot)
        if now.artist != self.track.artist { readCredit(now.artist) }
        if now != self.track { self.track = now }
        hotkeys.take(settings.hotkeys)
        if let link { media?.show(now, link.now.playback) }
        let open = snapshot.playback.state == .Stopped ? "" : now.path
        if open != peaksOf { (peaksOf, peaks) = (open, []) }
    }

    private func readFolders(_ file: Int64) {
        Task {
            let folders = await folders(of: file)
            if playing.file == file, playing.folders != folders { playing.folders = folders }
        }
    }

    private func readCredit(_ artist: String) {
        credit = artist.isEmpty ? [] : [CreditPart(text: artist, opens: false)]
        Task {
            if let parts = await creditParts([artist])[artist], track.artist == artist { credit = parts }
        }
    }

    /// The position while a track plays, and its waveform, made as it first plays and asked for every two seconds.
    private func follow() async {
        var asked = ContinuousClock.now
        while !Task.isCancelled, let link {
            computers.watch()
            if shown.playback.state != .Stopped, NSApp?.occlusionState.contains(.visible) != false { time.take(link.now) }
            if peaks.isEmpty, !peaksOf.isEmpty, settings.waveform.enabled, asked <= .now {
                asked = .now + .seconds(2)
                let path = peaksOf
                let found = try? await link.read { bridge, _ in bridge.waveform(std.string(path)) }
                if let found = found ?? nil, path == peaksOf { peaks = found }
            }
            try? await Task.sleep(for: .milliseconds(200))
        }
    }

    private func updateLook() {
        let appearance: NSAppearance? = switch settings.theme {
        case .Light: NSAppearance(named: .aqua)
        case .Dark, .Black: NSAppearance(named: .darkAqua)
        default: nil
        }
        if NSApp?.appearance?.name != appearance?.name { NSApp?.appearance = appearance }
        let dark = NSApp?.effectiveAppearance.bestMatch(from: [.aqua, .darkAqua]) == .darkAqua
        let chosen = Bridge.chosenAccent(settings)
        let next = Look(theme: settings.theme == .Black ? .black : dark ? .dark : .light, accent: chosen.value ?? Look.systemAccent)
        if next != look { look = next }
    }

    private func updateWords() {
        let language: String? = switch String(settings.language) {
        case "zh-TW": "zh-Hant"
        case "en-US": "en"
        default: nil
        }
        guard language != words.language else { return }
        words = Words(language: language)
        link?.tellDiscord(words)
        (notice, computers.said) = (nil, nil)
        alerts.close()
        // The menus and panels macOS words itself follow at the next start.
        UserDefaults.standard.set(language.map { [$0] }, forKey: "AppleLanguages")
    }

    private func recoveryText(_ recovery: Server.DataRecovery) -> String {
        var sentences: [String] = []
        if recovery.settings == .RestoredLastGood { sentences.append(words("Recovery_SettingsRestored")) }
        if recovery.settings == .Reset { sentences.append(words("Recovery_SettingsReset")) }
        if recovery.library == .RestoredBackup { sentences.append(words("Recovery_LibraryRestored")) }
        if recovery.library == .Rebuilt { sentences.append(words("Recovery_LibraryRebuilt")) }
        if sentences.isEmpty { return "" }
        sentences.append(words("Recovery_Kept", String(Bridge.dataFolder())))
        // A sentence after a full-width full stop needs no space.
        return sentences.reduce("") { $0 + ($0.isEmpty || $0.hasSuffix("。") ? "" : " ") + $1 }
    }

    func closeRecovery() { recovery = "" }

    // MARK: Pages

    func choose(_ page: Page) {
        showNowPlaying(.Closed)
        position.restore = 0
        trail.choose(page)
    }

    func open(_ page: Page) {
        showNowPlaying(.Closed)
        guard page != trail.page else { return }
        let offset = position.offset()
        position.restore = 0
        trail.open(page, leaving: offset)
    }

    func open(_ name: String, composer: Bool = false) { open(.person(Person(name: name, composer: composer))) }

    var canGoBack: Bool { nowPlaying != .Closed || trail.canGoBack }

    func goBack() { if !leaveNowPlaying() { position.restore = trail.goBack() } }
    func forget(albums gone: [Int64]) { if let offset = trail.forget(gone) { position.restore = offset } }

    /// Waits for the commands sent, then has the page shown read itself again.
    func reload() async {
        await link?.waitIdle()
        reloads += 1
    }

    func readPlaylists() async {
        guard let found = try? await link?.read({ bridge, _ in bridge.playlists() }) else { return }
        playlists = found
    }

    // MARK: Library folders

    func readRoots() async {
        guard let link, let found = try? await link.read({ bridge, _ in bridge.libraryRoots() }) else { return }
        roots = found
    }

    func addFolders(_ folders: [String]) async {
        for folder in folders {
            var command = Server.Command()
            command.kind = .AddLibraryRoot
            command.path = std.string(folder)
            submit(command)
        }
        // The folders are added beside the Server's command thread, so the list is read until they are there.
        let before = roots.count
        for _ in 0..<20 {
            await readRoots()
            if roots.count >= before + folders.count { break }
            try? await Task.sleep(for: .milliseconds(100))
        }
    }

    // MARK: Search

    func askSearch() { searchAsked += 1 }

    /// Each keystroke ends the query before it.
    func search(_ text: String) {
        searchText = text
        searching?.cancel()
        guard let link, !text.trimmingCharacters(in: .whitespaces).isEmpty else {
            suggestions = []
            return
        }
        searching = Task {
            guard let found = try? await link.read({ $0.searchLibrary(std.string(text), 0, 3, .init(from: nil), false, $1) }),
                  !Task.isCancelled
            else { return }
            suggestions = suggested(found, for: text)
        }
    }

    private func suggested(_ found: Server.LibrarySearchResults, for text: String) -> [Suggestion] {
        var list: [Suggestion] = []
        func add(_ target: Suggestion.Target, _ title: std.string, _ subtitle: String = "", _ group: String) {
            list.append(Suggestion(id: list.count, target: target, title: String(title), subtitle: subtitle, group: words(group)))
        }
        for track in found.tracks.tracks {
            add(.track(path: String(track.path)), track.title, "\(track.artist) · \(track.album)", "Search_Tracks")
        }
        for album in found.albums { add(.album(album.id), album.title, String(album.artist), "Search_Albums") }
        for name in found.artists { add(.artist, name, "", "Search_Artists") }
        list.append(Suggestion(id: list.count, target: .all, title: words("Search_All", text)))
        return list
    }

    func take(_ suggestion: Suggestion) {
        closeSuggestions()
        switch suggestion.target {
        case .track(let path):
            queue(.QueueReplace, [path])
        case .album(let id): open(.album(id, title: suggestion.title))
        case .artist: open(suggestion.title)
        case .all: submitSearch()
        }
    }

    func submitSearch() {
        closeSuggestions()
        guard !searchText.trimmingCharacters(in: .whitespaces).isEmpty else { return }
        open(.search(searchText))
    }

    func closeSuggestions() {
        searching?.cancel()
        suggestions = []
    }

    // MARK: Playback

    func submit(_ kind: Server.CommandKind) {
        var command = Server.Command()
        command.kind = kind
        submit(command)
    }

    /// Ten seconds on or back in the track playing.
    func skip(forward: Bool) {
        guard let playback = link?.now.playback, let rate = playback.source.value?.sampleRate, rate > 0 else { return }
        let step = UInt64(rate) * 10
        var target = forward ? playback.position + step : playback.position - min(step, playback.position)
        if playback.total > 0 { target = min(target, playback.total) }
        var command = Server.Command()
        command.kind = .Seek
        command.frame = target
        submit(command)
    }

    func submit(_ command: Server.Command, taken: @escaping @MainActor (Server.CommandStamp?) -> Void = { _ in }) {
        guard let link else { return taken(nil) }
        link.submit(command) { [alerts] stamp in
            if let stamp { alerts.submitted(stamp.id, command) }
            taken(stamp)
        }
    }

    func submitted(_ command: Server.Command) async -> Server.CommandStamp? {
        await withCheckedContinuation { done in submit(command) { done.resume(returning: $0) } }
    }
}
