// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import UniformTypeIdentifiers

/// A line over the page about what was just done, which closes by itself.
struct Notice {
    enum Kind { case done, warning, failed }

    var kind = Kind.done
    var title: String
    var message = ""
    var playlist: Int64 = 0
    var undo: Handed<Server.PlaylistUndo>?
    var cleared: Handed<ui.ClearedQueue>?
    let id = UUID()
}

/// An album and the question which others are the same one.
struct Merging: Identifiable {
    let id: Int64
    let title: String
}

/// Rows of a listing an action is for: those shown as it was offered, whatever the list shows once it runs.
@MainActor
struct Selection {
    let store: RowStore
    private let indexes: IndexSet
    private let revision: UInt64?
    private let held: [Row]?

    init(store: RowStore, indexes: IndexSet) {
        (self.store, self.indexes, revision, held) = (store, indexes, store.revision, store.held(indexes))
    }

    /// The whole list as the Server has it now.
    init(all store: RowStore) {
        (self.store, indexes, revision, held) = (store, IndexSet(0..<store.total), store.revision, nil)
    }

    /// Those not all here are read, which a library changed since refuses.
    func rows() async throws -> [Row] {
        if let held { return held }
        return try await store.rows(at: indexes, revision)
    }
}

extension Server.PlaylistSource {
    init(_ kind: Kind, id: Int64 = 0, file: Int64 = 0, value: String = "") {
        self.init()
        (self.kind, self.id, track.file, self.value) = (kind, id, file, std.string(value))
    }
}

// What the pages' lists and menus do.
extension AppModel {
    var columns: Columns {
        dragged ?? Columns(title: settings.trackColumns.title, artist: settings.trackColumns.artist, album: settings.trackColumns.album)
    }

    func keep(_ columns: Columns) {
        change { $0.trackColumns = .init(title: columns.title, artist: columns.artist, album: columns.album) }
        dragged = nil
    }

    // MARK: The queue

    func queue(_ kind: Server.CommandKind, _ paths: [String], from index: Int = 0) {
        guard !paths.isEmpty else { return }
        var command = Server.Command()
        command.kind = kind
        for path in paths { command.sources.push_back(Server.TrackSource(std.string(path), .init())) }
        command.index = UInt64(index)
        submit(command)
    }

    /// What the rows hold, once read.
    func with(_ selection: Selection, _ act: ([Row]) async -> Void) async {
        do { await act(try await selection.rows()) } catch ServerFault.changed {
            show(Notice(kind: .warning, title: words("Library_SelectionChangedTitle"), message: words("Library_SelectionChangedText")))
        } catch { NSLog("CamelPlayer: the selection was not read: \(error)") }
    }

    /// The tracks of the rows; a folder stands for those in it and below it.
    func queue(_ kind: Server.CommandKind, _ selection: Selection) {
        Task {
            await with(selection) { rows in
                var paths: [String] = []
                for row in rows { paths += row.folder ? await tracks(below: row.id).map(\.value) : [row.value] }
                queue(kind, paths.filter { !$0.isEmpty })
            }
        }
    }

    // MARK: Favorites and statistics

    func setFavorite(_ favorite: Bool, files: [Int64], refused: @escaping @MainActor () -> Void = {}) {
        guard !files.isEmpty else { return }
        var command = Server.Command()
        command.kind = .SetFavorite
        command.favorite = favorite
        for file in Set(files) { command.tracks.push_back(Server.LibraryTrackKey(file: file)) }
        submit(command) { if $0 == nil { refused() } }
    }

    func setFavorite(_ favorite: Bool, albums: [Int64]) {
        guard !albums.isEmpty else { return }
        var command = Server.Command()
        command.kind = .SetAlbumFavorite
        command.favorite = favorite
        for album in albums { command.albums.push_back(album) }
        submit(command)
    }

    func setFavorite(_ favorite: Bool, people: [Person]) {
        guard !people.isEmpty else { return }
        var command = Server.Command()
        command.kind = .SetArtistFavorite
        command.favorite = favorite
        for person in people { command.artists.push_back(person.filter) }
        submit(command)
    }

    func heart(_ row: Row, in store: RowStore) {
        store.mark([row.file], favorite: !row.favorite)
        setFavorite(!row.favorite, files: [row.file]) { store.mark([row.file], favorite: row.favorite) }
    }

    private func resetStatistics(_ rows: [Row]) async {
        let files = Set(rows.map(\.file)).subtracting([0])
        guard !files.isEmpty,
              await Dialog.ask(words("Library_ResetStatisticsTitle"), words.counted("Library_ResetStatisticsText", files.count),
                               primary: words("Library_ResetStatisticsPrimary"), cancel: words("Playlist_Cancel"), safe: true)
        else { return }
        var command = Server.Command()
        command.kind = .ResetPlayStatistics
        for file in files { command.tracks.push_back(Server.LibraryTrackKey(file: file)) }
        submit(command)
    }

    // MARK: Context menus

    func queueEntries(_ selection: Selection) -> [MenuEntry] {
        [MenuEntry(title: words("Library_MenuPlayNext"), icon: .next) { self.queue(.QueuePlayNext, selection) },
         MenuEntry(title: words("Library_MenuAddQueue"), icon: .add) { self.queue(.QueueAdd, selection) }]
    }

    private func favoriteEntries(_ add: String, _ remove: String, _ mark: @escaping (Bool) async -> Void) -> [MenuEntry] {
        [MenuEntry(title: words(add), icon: .heartFilled) { Task { await mark(true) } },
         MenuEntry(title: words(remove), icon: .heart) { Task { await mark(false) } }]
    }

    func trackMarks(_ selection: Selection) -> [MenuEntry] {
        favoriteEntries("Marks_AddFavorite", "Marks_RemoveFavorite") { [self] favorite in
            await with(selection) { rows in
                let files = rows.map(\.file).filter { $0 != 0 }
                selection.store.mark(files, favorite: favorite)
                setFavorite(favorite, files: files) {
                    for was in [true, false] { selection.store.mark(rows.filter { $0.favorite == was }.map(\.file), favorite: was) }
                }
                await reload()
            }
        }
    }

    /// A list's tracks, opened on `row`.
    func trackMenu(_ row: Row, _ selection: Selection, resets: Bool = true) -> [MenuEntry] {
        queueEntries(selection) + [.separator] + playlistEntries(selection, \.trackSource) + [.separator] + trackMarks(selection)
            + (resets ? [MenuEntry(title: words("Library_MenuResetStatistics"), icon: .arrowClockwise) { [self] in
                Task { await with(selection) { await resetStatistics($0) } }
            }] : []) + detailsEntries(row)
    }

    /// An album page's tracks, which may also go to another album or disc.
    func albumTrackMenu(_ row: Row, _ selection: Selection, title: String) -> [MenuEntry] {
        trackMenu(row, selection) + [
            .separator,
            MenuEntry(title: words("Library_SplitTracks"), icon: .cut) { Task { await self.split(selection, from: title) } },
            MenuEntry(title: words("Library_SetDisc"), icon: .numberSymbol) { Task { await self.setDisc(selection) } },
            MenuEntry(title: words("Library_RestoreDisc"), icon: .arrowUndo) { Task { await self.putDisc(selection, 0) } },
        ]
    }

    func cardMenu(_ row: Row, _ store: RowStore, _ indexes: IndexSet) -> [MenuEntry] {
        let selection = Selection(store: store, indexes: indexes)
        return playlistEntries(selection, \.albumSource) + [.separator]
            + favoriteEntries("Marks_AddFavoriteAlbum", "Marks_RemoveFavoriteAlbum") { [self] favorite in
                await with(selection) {
                    setFavorite(favorite, albums: $0.map(\.id))
                    await reload()
                }
            } + [.separator] + albumEntries(row.id, row.title)
    }

    /// What is put right by hand about an album.
    func albumEntries(_ album: Int64, _ title: String) -> [MenuEntry] {
        let fixes = Task { try? await link?.read { bridge, _ in bridge.albumFixes(album) } }
        return [
            MenuEntry(title: words("Library_MergeAlbums.Text")) { self.merging = Merging(id: album, title: title) },
            MenuEntry(title: words("Library_Unmerge.Text")) {
                Task { await self.fix("Library_UnmergedDone", { $0.unmergeAlbum(album) }) }
            }.shown { await fixes.value?.merged ?? 0 > 0 },
            MenuEntry(title: words("Library_UndoSplit.Text")) {
                Task { await self.fix("Library_UndoSplitDone", { $0.undoSplit(album) }) }
            }.shown { await fixes.value?.split ?? false },
        ]
    }

    func personMenu(_ row: Row, _ store: RowStore, _ indexes: IndexSet) -> [MenuEntry] {
        let selection = Selection(store: store, indexes: indexes)
        let role = row.composer ? "Composer" : "Artist"
        return playlistEntries(selection, \.personSource) + [.separator]
            + favoriteEntries("Marks_AddFavorite" + role, "Marks_RemoveFavorite" + role) { [self] favorite in
                await with(selection) {
                    setFavorite(favorite, people: $0.filter { !$0.value.isEmpty }.map { Person(name: $0.value, composer: $0.composer) })
                    await reload()
                }
            }
    }

    /// A genre or a year.
    func groupMenu(_ store: RowStore, _ indexes: IndexSet, years: Bool) -> [MenuEntry] {
        playlistEntries(Selection(store: store, indexes: indexes), years ? \.yearSource : \.genreSource)
    }

    // MARK: Smart lists

    /// Replaces the queue with the whole list: its tracks, or those of its albums in album order.
    func play(all rows: RowStore, albums: Bool, shuffled: Bool) {
        Task {
            await with(Selection(all: rows)) { rows in
                var paths = rows.map(\.value).filter { !$0.isEmpty }
                if albums {
                    let ids = rows.map(\.id)
                    let found = try? await link?.read { $0.albumTrackPaths(Bridge.Ids(ids), $1) }
                    paths = (found ?? Bridge.Texts()).map { String($0) }
                }
                queue(.QueueReplace, shuffled ? paths.shuffled() : paths)
            }
        }
    }

    /// A playlist named after the list, holding what it lists now.
    func save(all rows: RowStore, albums: Bool, named name: String) {
        Task {
            await with(Selection(all: rows)) {
                await add(Bridge.Sources($0.compactMap { albums ? $0.albumSource : $0.trackSource }), to: nil, named: name)
            }
        }
    }

    // MARK: Albums put right by hand

    /// Runs a change of the library's albums and has the page read itself again.
    func fix(_ done: String, _ change: @escaping @Sendable (Bridge.ServerBridge) -> Bridge.DoneOutcome, _ name: String = "") async {
        do {
            _ = try await link?.read { bridge, _ in change(bridge) }
            announce(words(done, name))
            var gone: [Int64] = []
            for album in trail.albums where (try? await link?.read({ $0.album(album, $1) }))?.tracks.empty() != false { gone.append(album) }
            forget(albums: gone)
            reloads += 1
        } catch { NSLog("CamelPlayer: the album was not changed: \(error)") }
    }

    private func split(_ selection: Selection, from title: String) async {
        // The album's own title would join the tracks to it again.
        let name = await Dialog.text(
            words("Library_SplitTitle"), words("Library_SplitNote"), label: words("Library_SplitName"), value: title,
            primary: words("Library_SplitPrimary"), cancel: words("Reset_Cancel")
        ) { !$0.trimmed.isEmpty && $0.trimmed != title }
        guard let name = name?.trimmed else { return }
        await with(selection) { rows in
            let tracks = rows.map(\.id)
            await fix("Library_SplitDone", { $0.splitTracks(Bridge.Ids(tracks), std.string(name)) }, name)
        }
    }

    private func setDisc(_ selection: Selection) async {
        let disc = await Dialog.text(
            words("Library_SetDiscTitle"), label: words("Library_SetDiscNumber"), value: "1",
            primary: words("Library_SetDiscPrimary"), cancel: words("Reset_Cancel")
        ) { (1...999).contains(Int64($0.trimmed) ?? 0) }
        if let disc = disc.flatMap({ Int64($0.trimmed) }) { await putDisc(selection, disc) }
    }

    private func putDisc(_ selection: Selection, _ disc: Int64) async {
        await with(selection) { rows in
            let tracks = rows.map(\.id)
            await fix(disc == 0 ? "Library_DiscRestoredDone" : "Library_DiscSetDone") { $0.setDisc(Bridge.Ids(tracks), disc) }
        }
    }

    // MARK: Playlists

    func show(_ notice: Notice) {
        self.notice = notice
        Task {
            try? await Task.sleep(for: .seconds(10))
            if self.notice?.id == notice.id { self.notice = nil }
        }
    }

    /// Entries that make a playlist of the rows or add them to one. `source` says which kind of thing a row is.
    func playlistEntries(_ selection: Selection, _ source: @escaping (Row) -> Server.PlaylistSource?) -> [MenuEntry] {
        func save(to playlist: Int64?, named name: String = "") async {
            await with(selection) { rows in
                await add(Bridge.Sources(rows.compactMap(source)), to: playlist, named: name)
            }
        }
        var lists = playlists.map { playlist in
            MenuEntry(title: String(playlist.name)) { Task { await save(to: playlist.id) } }
        }
        if !lists.isEmpty { lists.append(.separator) }
        lists.append(MenuEntry(title: words("Library_MenuNewPlaylist")) { [self] in
            Task {
                let name = await Dialog.text(
                    words("Playlist_NewTitle"), label: words("Playlist_NameLabel"), placeholder: words("Playlist_NamePlaceholder"),
                    primary: words("Playlist_ConfirmCreate"), cancel: words("Playlist_Cancel"))
                if let name { await save(to: nil, named: name) }
            }
        })
        return [
            MenuEntry(title: words("Library_MenuCreatePlaylist"), icon: .folderAdd) { Task { await save(to: nil) } },
            MenuEntry(title: words("Library_MenuAddToPlaylist"), icon: .musicNote1, children: lists),
        ]
    }

    func add(_ sources: Bridge.Sources, to playlist: Int64?, named name: String) async {
        guard let link else { return }
        let sources = Handed(value: sources)
        do {
            let preview = sources.value.empty() ? .init() : try await link.read { $0.previewSelection(sources.value, $1) }
            if preview.tracks == 0 {
                return show(Notice(title: words("Playlist_NothingAdded"), message: words("Playlist_NothingAddedText")))
            }
            if preview.tracks > 1000 {
                let minutes = preview.durationMs / 60_000
                let length = minutes < 24 * 60 ? clock(preview.durationMs)
                    : words("Home_DaysHours", String(minutes / (24 * 60)), String(minutes / 60 % 24))
                let text = words("Playlist_ConfirmText", preview.tracks.formatted(.number.locale(Locale(identifier: "en_US"))), length)
                guard await Dialog.ask(words("Playlist_ConfirmTitle"), text,
                                       primary: words(playlist == nil ? "Playlist_ConfirmCreate" : "Playlist_ConfirmAdd"),
                                       cancel: words("Playlist_Cancel"))
                else { return }
            }
            let change = try await link.read { bridge, _ in
                playlist.map { bridge.addToPlaylist($0, sources.value) } ?? bridge.createPlaylist(std.string(name), sources.value)
            }
            await readPlaylists()
            reloads += 1
            show(told(change, created: playlist == nil))
            if playlist == nil { renaming = change.playlist }
        } catch { show(Notice(kind: .failed, title: words("Playlist_Failed"))) }
    }

    func told(_ change: Server.PlaylistChange, created: Bool) -> Notice {
        let skipped = change.skippedUnavailable + change.skippedDuplicates + change.skippedExisting
        let message = words.counted("Library_Tracks", Int(change.added)) + (skipped == 0 ? "" : " · " + words("Playlist_Skipped", String(skipped)))
        let added = created || change.added > 0
        return Notice(title: words(created ? "Playlist_Created" : added ? "Playlist_Added" : "Playlist_NothingAddedTo", String(change.name)),
                      message: message, playlist: change.playlist, undo: added ? Handed(value: change.undo) : nil)
    }

    func undo(_ undo: Server.PlaylistUndo) {
        notice = nil
        let asked = Handed(value: undo)
        Task {
            let undone = (try? await link?.read { bridge, _ in bridge.undoPlaylist(asked.value) }) ?? false
            show(Notice(kind: undone ? .done : .failed, title: words(undone ? "Playlist_Undone" : "Playlist_UndoFailed")))
            await readPlaylists()
            if undone, undo.created, trail.page == .playlist(undo.playlist) { choose(.tag(.playlists)) } else { reloads += 1 }
        }
    }

    func rename(_ playlist: Int64, to name: String) async {
        var edit = Server.PlaylistEdit()
        (edit.kind, edit.playlist, edit.name) = (.Rename, playlist, std.string(name))
        let asked = Handed(value: edit)
        do { _ = try await link?.read { bridge, _ in bridge.editPlaylist(asked.value) } } catch {
            show(Notice(kind: .failed, title: words("Playlist_Failed")))
        }
        await readPlaylists()
        reloads += 1
    }

    func importPlaylist() async {
        let panel = NSOpenPanel()
        panel.allowedContentTypes = ["m3u8", "m3u"].compactMap { UTType(filenameExtension: $0) }
        guard panel.runModal() == .OK, let file = panel.url?.path(percentEncoded: false), let link else { return }
        do {
            let change = try await link.read { bridge, _ in bridge.importPlaylist(std.string(file)) }
            var message = words.counted("Library_Tracks", Int(change.added))
            if change.skippedUnavailable > 0 { message += " · " + words.counted("Playlist_SkippedUrls", Int(change.skippedUnavailable)) }
            await readPlaylists()
            show(Notice(title: words("Playlist_Imported", String(change.name)), message: message))
            choose(.playlist(change.playlist))
        } catch { show(Notice(kind: .failed, title: words("Playlist_ImportFailed"), message: file)) }
    }

    func exportPlaylist(_ playlist: Int64, named name: String) async {
        let panel = NSSavePanel()
        panel.allowedContentTypes = [UTType(filenameExtension: "m3u8")].compactMap(\.self)
        // M3U and M3U8 are one type, whose own extension is m3u.
        panel.nameFieldStringValue = name.replacing("/", with: "-") + ".m3u8"
        panel.isExtensionHidden = false
        guard panel.runModal() == .OK, let file = panel.url?.path(percentEncoded: false), let link else { return }
        do {
            _ = try await link.read { bridge, _ in bridge.exportPlaylist(playlist, std.string(file)) }
            show(Notice(title: words("Playlist_Exported"), message: file))
        } catch { show(Notice(kind: .failed, title: words("Playlist_ExportFailed"), message: file)) }
    }

    // MARK: Go to playing

    /// The playing track where a list shows it, otherwise on its album's page.
    func goToPlaying() {
        guard let link, playing.file != 0 else { return }
        let playing = playing, order = settings.libraryOrder, page = trail.page
        Task {
            var place: Int64 = -1
            switch page {
            case .tag(.albums), .albums, .genre, .year:
                let sort = order.albumSort, down = order.albumsDescending
                let filter = page.filter
                place = (try? await link.read { $0.albumPosition(sort, down, filter.value, playing.album, $1) }) ?? -1
            case .tag(.folders), .folder:
                let folders = playing.folders.isEmpty ? await folders(of: playing.file) : playing.folders
                guard let last = folders.last, self.playing.file == playing.file, trail.page == page else { return }
                self.playing.folders = folders
                sought = playing.file
                if !settings.folderTree { open(.folder(last)) }
                return
            case .tag(.tracks), .tracks:
                let sort = order.trackSort, down = order.tracksDescending
                let filter = page.filter
                place = (try? await link.read { $0.trackPosition(sort, down, filter.value, playing.file, $1) }) ?? -1
            default: break
            }
            guard trail.page == page else { return }
            if place >= 0 { return show(Int(place), select: page.listsTracks) }
            guard playing.album > 0 else { return }
            open(.album(playing.album, title: playing.albumTitle))
            sought = playing.file
        }
    }

    func folders(of file: Int64) async -> [Int64] {
        (try? await link?.read { bridge, _ in bridge.fileFolders(file) }).map { Array($0) } ?? []
    }

    func show(_ index: Int, select: Bool = false) { reveal = Reveal(id: reveal.id + 1, index: index, select: select) }
}

extension Row {
    var trackSource: Server.PlaylistSource? { folder ? .init(.Folder, id: id) : file == 0 ? nil : .init(.Track, file: file) }
    var albumSource: Server.PlaylistSource? { id == 0 ? nil : .init(.Album, id: id) }
    var genreSource: Server.PlaylistSource? { value.isEmpty ? nil : .init(.Genre, value: value) }
    var yearSource: Server.PlaylistSource? { Int64(value).flatMap { $0 == 0 ? nil : .init(.Year, id: $0) } }
    var personSource: Server.PlaylistSource? { value.isEmpty ? nil : .init(composer ? .Composer : .Artist, value: value) }
}

extension Person {
    var filter: Server.LibraryGroupFilter { filter(.Any) }

    func filter(_ role: Server.LibraryAlbumRole) -> Server.LibraryGroupFilter {
        .init(field: composer ? .Composer : .Artist, value: std.string(name), role: role)
    }
}

extension Page {
    /// What the whole list behind a View all is of.
    var filter: Handed<Bridge.GroupFilter> {
        switch self {
        case .tracks(let person): Handed(value: .init(person.filter))
        case .albums(let person, let guest): Handed(value: .init(person.filter(guest ? .Guest : .Own)))
        case .genre(let name): Handed(value: .init(.init(field: .Genre, value: std.string(name), role: .Any)))
        case .year(let name): Handed(value: .init(.init(field: .Year, value: std.string(name), role: .Any)))
        default: Handed(value: .init())
        }
    }

    var listsTracks: Bool {
        switch self {
        case .tag(.tracks), .tracks: true
        default: false
        }
    }
}

extension camel.LibraryOrder {
    var albumSort: Server.AlbumSort { .init(rawValue: albums.rawValue)! }
    var trackSort: Server.TrackSort { .init(rawValue: tracks.rawValue)! }
}

extension String {
    var trimmed: String { trimmingCharacters(in: .whitespacesAndNewlines) }
}
