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
    var trail = Trail()
    var paneOpen = true
    var smartOpen = false
    var guideShown = false
    var searchText = ""
    /// Raised to put the keyboard in the search field.
    private(set) var searchAsked = 0

    @ObservationIgnored private(set) var link: ServerLink?
    @ObservationIgnored private var searching: Task<Void, Never>?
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
        updateLook()
    }

    func open() async {
        guard link == nil else { return }
        opening = .waiting
        do {
            let link = try await ServerLink.open()
            self.link = link
            link.changed = { [weak self] in self?.take() }
            take()
            recovery = recoveryText(link.dataRecovery)
            opening = .open
            await readRoots()
            // Only a new installation sees the guide by itself: never finished or skipped, and no folder yet.
            guideShown = !settings.firstRunDone && roots.isEmpty
        } catch {
            opening = .failed(error as? ServerFault ?? .other(error.localizedDescription))
        }
    }

    func close() async {
        searching?.cancel()
        await link?.close()
        link = nil
    }

    // MARK: Settings

    func change(_ edit: (inout Server.SettingsDto) -> Void) {
        edit(&settings)
        updateLook()
        updateWords()
        var command = Server.Command()
        command.kind = .ApplySettings
        command.settings = .init(settings)
        submit(command)
    }

    func chooseOutput(_ backend: camel.Backend, _ id: String) {
        change { $0 = Bridge.withOutput($0, backend, std.string(id), devices) }
    }

    private func take() {
        guard let snapshot = link?.snapshot else { return }
        settings = snapshot.settings
        if devices.revision != snapshot.devices.revision { devices = snapshot.devices }
        updateLook()
        updateWords()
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

    // MARK: Library folders

    func readRoots() async {
        guard let link, let found = try? await link.read({ bridge, _ in bridge.libraryRoots() }) else { return }
        roots = found
    }

    func addFolders(_ folders: [URL]) async {
        for folder in folders {
            var command = Server.Command()
            command.kind = .AddLibraryRoot
            command.path = std.string(folder.path(percentEncoded: false))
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
            var command = Server.Command()
            command.kind = .QueueReplace
            command.sources.push_back(Server.TrackSource(std.string(path), .init(), .init()))
            command.index = 0
            submit(command)
        case .album(let id): trail.open(.album(id, title: suggestion.title))
        case .artist: trail.open(.artist(suggestion.title))
        case .all: submitSearch()
        }
    }

    func submitSearch() {
        closeSuggestions()
        guard !searchText.trimmingCharacters(in: .whitespaces).isEmpty else { return }
        trail.open(.search(searchText))
    }

    func closeSuggestions() {
        searching?.cancel()
        suggestions = []
    }

    /// The playing track's album, over the page shown; MAC-R12 finds the track's row where one is listed.
    func goToPlaying() {
        guard let snapshot = link?.snapshot, let entry = snapshot.queue.entries.first(where: { $0.id == snapshot.queueEntryId }),
              entry.albumId != 0
        else { return }
        trail.open(.album(entry.albumId, title: String(entry.album)))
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

    private func submit(_ command: Server.Command) {
        do { try link?.submit(command) } catch { NSLog("CamelPlayer: a command was not taken: \(error)") }
    }
}
