// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI

/// Every playlist, and importing one.
struct PlaylistsPage: View {
    let model: AppModel
    @State private var rows = RowStore()
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words
        VStack(alignment: .leading, spacing: 12) {
            HStack(spacing: 12) {
                VStack(alignment: .leading, spacing: 0) {
                    PageTitle(text: words("Playlist_PageTitle"))
                    Text(words.counted("Playlist_Count", model.playlists.count)).foregroundStyle(look.color(.textFillColorSecondary))
                }
                Spacer()
                Button { Task { await model.importPlaylist() } } label: { IconLabel(icon: .arrowImport, text: words("Playlist_Import.Text")) }
                    .buttonStyle(FilledButtonStyle())
            }
            if model.playlists.isEmpty { Text(words("Playlist_None")).foregroundStyle(look.color(.textFillColorSecondary)) }
            RowTable(model: model, rows: rows, style: .playlists, name: words("Playlist_PageTitle"), actions: RowActions(
                open: { _, row in model.choose(.playlist(row.id)) }))
        }
        .rereading(model) {
            await model.readPlaylists()
            let next = model.playlists.map(model.words.row)
            if next != rows.all { rows.all = next }
        }
    }
}

/// A playlist's entries as the window shows them, which an edit changes at once. Edits and reads go to the Server one
/// after another, each edit naming the state it is for; one refused shows the playlist as it is saved.
@MainActor
@Observable
final class PlaylistStore {
    let id: Int64
    let rows = RowStore()
    private(set) var name = ""
    private(set) var loaded = false
    @ObservationIgnored private let link: ServerLink
    @ObservationIgnored private let words: Words
    @ObservationIgnored private var revision: Int64 = -1
    @ObservationIgnored private var last: Task<Void, Never>?
    @ObservationIgnored private var waiting = 0
    /// Rises as an edit is refused, which those queued after it go with.
    @ObservationIgnored private var attempt = 0
    @ObservationIgnored var refused: (() -> Void)?

    init(_ id: Int64, _ link: ServerLink, _ words: Words) { (self.id, self.link, self.words) = (id, link, words) }

    private func queue(_ work: @escaping @MainActor () async -> Void) -> Task<Void, Never> {
        let before = last
        let task = Task {
            await before?.value
            await work()
        }
        last = task
        return task
    }

    /// Reads it unless it is as shown; an edit made while reading has it read again after.
    func read() async { await queue { [self] in await load() }.value }

    private func load() async {
        guard waiting == 0, let list = try? await link.read({ bridge, _ in bridge.playlists() }),
              let mine = list.first(where: { $0.id == id })
        else { return }
        if name != String(mine.name) { name = String(mine.name) }
        var found: [Row] = [], state: Int64 = -1, total = 0
        repeat {
            let offset = Int64(found.count)
            guard let page = try? await link.read({ [id] bridge, _ in bridge.playlistItems(id, offset, 500) }) else { return }
            guard state < 0 || state == page.revision else { return }
            (state, total) = (page.revision, Int(page.total))
            if page.items.empty() { break }
            found += page.items.map(words.row)
        } while found.count < total
        guard waiting == 0 else { return }
        revision = state
        if found != rows.all { rows.all = found }
        loaded = true
    }

    func edit(_ kind: Server.PlaylistEdit.Kind, reading: Bool = false, _ fill: (inout Server.PlaylistEdit) -> Void) async -> Bool {
        var edit = Server.PlaylistEdit()
        (edit.kind, edit.playlist) = (kind, id)
        fill(&edit)
        let asked = edit, mine = attempt
        var done = false
        waiting += 1
        await queue { [self] in
            defer { waiting -= 1 }
            guard mine == attempt else { return }
            var edit = asked
            edit.revision = .init(revision)
            let sent = Handed(value: edit)
            do {
                revision = try await link.read { bridge, _ in bridge.editPlaylist(sent.value) }.revision
                done = true
            } catch {
                attempt += 1
                refused?()
            }
        }.value
        if !done || reading || kind == .Rename { await read() }
        return done
    }

    func ids(_ indexes: IndexSet) -> Set<Int64> { Set(indexes.map { rows.all[$0].id }) }

    /// Where those entries are now; another device may change the playlist while a menu is open.
    func places(_ ids: Set<Int64>) -> IndexSet { IndexSet(rows.all.indices.filter { ids.contains(rows.all[$0].id) }) }

    func remove(_ indexes: IndexSet) {
        guard !indexes.isEmpty else { return }
        let gone = indexes.map { rows.all[$0].id }
        rows.all = rows.all.enumerated().filter { !indexes.contains($0.offset) }.map(\.element)
        Task { _ = await edit(.Remove) { $0.items = Bridge.Ids(gone) } }
    }

    /// Moves the rows before the one now at `target`.
    func move(_ indexes: IndexSet, to target: Int) {
        let (next, place) = Self.moved(rows.all, indexes, to: target)
        guard next != rows.all else { return }
        let items = indexes.map { rows.all[$0].id }
        rows.all = next
        Task {
            _ = await edit(.Move) {
                $0.items = Bridge.Ids(items)
                $0.position = Int64(place)
            }
        }
    }

    /// The rows after such a move, and the first moved one's place among those that stayed.
    nonisolated static func moved<T>(_ rows: [T], _ indexes: IndexSet, to target: Int) -> ([T], Int) {
        let place = target - indexes.count(in: 0..<target)
        var next = rows.enumerated().filter { !indexes.contains($0.offset) }.map(\.element)
        next.insert(contentsOf: indexes.map { rows[$0] }, at: place)
        return (next, place)
    }
}

struct PlaylistPage: View {
    let model: AppModel
    let playlist: Int64
    @State private var store: PlaylistStore?
    @State private var sorted: UInt8?
    @State private var descending = false
    @Environment(\.look) private var look

    var body: some View {
        if let store {
            VStack(alignment: .leading, spacing: 12) {
                header(store)
                ColumnHeader(model: model, style: .entries, keys: [0, 1, 2, 6], more: { [
                    sortEntry(3, "Playlist_SortAlbumArtist.Text"), sortEntry(4, "Playlist_SortYear.Text"),
                    sortEntry(5, "Playlist_SortTrackNumber.Text"), sortEntry(7, "Playlist_SortAdded.Text"),
                ] }, sort: { key in sort(key, model.words("Library_Sort" + (key == 6 ? "Duration" : ["Title", "Artist", "Album"][Int(key)]))) })
                if store.loaded, store.rows.total == 0 {
                    Text(model.words("Playlist_EmptyPlaylist")).foregroundStyle(look.color(.textFillColorSecondary))
                }
                list(store)
            }
            .rereading(model) { await store.read() }
        } else {
            Color.clear.onAppear {
                guard let link = model.link else { return }
                let store = PlaylistStore(playlist, link, model.words)
                store.refused = { [model] in model.show(Notice(kind: .failed, title: model.words("Playlist_EditFailed"))) }
                self.store = store
            }
        }
    }

    private func header(_ store: PlaylistStore) -> some View {
        let words = model.words
        return HStack(spacing: 12) {
            VStack(alignment: .leading, spacing: 0) {
                PageTitle(text: store.name)
                Text(detail(store)).lineLimit(1).foregroundStyle(look.color(.textFillColorSecondary))
            }
            Spacer(minLength: 0)
            HStack(spacing: 8) {
                Button { play(store, 0) } label: { IconLabel(icon: .play, text: words("Playlist_Play.Text")) }
                    .buttonStyle(FilledButtonStyle(accent: true))
                button(.rename, "Playlist_Rename.Text") { await rename(store) }
                button(.arrowExportLtr, "Playlist_Export.Text") { await model.exportPlaylist(playlist, named: store.name) }
                button(.delete, "Playlist_Delete.Text") { await delete(store) }
            }
            .fixedSize()
        }
    }

    private func button(_ icon: Icon, _ key: String, _ act: @escaping @MainActor () async -> Void) -> some View {
        Button { Task { await act() } } label: { IconLabel(icon: icon, text: model.words(key)) }.buttonStyle(FilledButtonStyle())
    }

    private func detail(_ store: PlaylistStore) -> String {
        guard store.loaded else { return "" }
        let words = model.words, rows = store.rows.all, gone = rows.count(where: \.unavailable)
        let length = rows.reduce(0) { $0 + $1.durationMs }
        var said = [words.counted("Library_Tracks", store.rows.total)]
        if length > 0 { said.append(clock(length)) }
        if gone > 0 { said.append(words("Playlist_UnavailableCount", "\(gone)")) }
        return said.joined(separator: " · ")
    }

    private func list(_ store: PlaylistStore) -> some View {
        RowTable(model: model, rows: store.rows, style: .entries, name: store.name, reveal: model.reveal, actions: RowActions(
            open: { index, _ in play(store, index) }, doubleClick: true,
            menu: { row, indexes in NSMenu(menu(row, store, indexes)) },
            heart: { model.heart($0, in: store.rows) },
            remove: { store.remove($0) }, move: { store.move($0, to: $1) }))
    }

    private func menu(_ row: Row, _ store: PlaylistStore, _ indexes: IndexSet) -> [MenuEntry] {
        let words = model.words, selection = Selection(store: store.rows, indexes: indexes), picked = store.ids(indexes)
        // Statistics are reset in the library's lists.
        var entries = model.trackMenu(row, selection, resets: false)
        entries.insert(contentsOf: [
            MenuEntry(title: words("Playlist_Remove"), icon: .subtract) { store.remove(store.places(picked)) },
            MenuEntry(title: words("Dsp_MoveUp"), icon: .chevronUp, enabled: indexes.first != 0) { step(store, store.places(picked), -1) },
            MenuEntry(title: words("Dsp_MoveDown"), icon: .chevronDown, enabled: indexes.last != store.rows.total - 1) { step(store, store.places(picked), 1) },
        ], at: 2)
        return entries
    }

    private func step(_ store: PlaylistStore, _ indexes: IndexSet, _ by: Int) {
        if let target = steppedTarget(indexes, by, of: store.rows.total) { store.move(indexes, to: target) }
    }

    private func play(_ store: PlaylistStore, _ index: Int) { model.queue(.QueueReplace, store.rows.all.map(\.value), from: index) }

    private func rename(_ store: PlaylistStore) async {
        let words = model.words
        let name = await Dialog.text(words("Playlist_RenameTitle"), label: words("Playlist_NameLabel"), value: store.name,
                                     primary: words("Playlist_RenamePrimary"), cancel: words("Playlist_Cancel"))
        guard let name, !name.isEmpty, name != store.name else { return }
        _ = await store.edit(.Rename) { $0.name = std.string(name) }
        await model.readPlaylists()
    }

    private func delete(_ store: PlaylistStore) async {
        let words = model.words
        guard await Dialog.ask(words("Playlist_DeleteTitle", store.name), words("Playlist_DeleteText"),
                               primary: words("Playlist_DeletePrimary"), cancel: words("Playlist_Cancel"), safe: true),
              await store.edit(.Delete, { _ in })
        else { return }
        await model.readPlaylists()
        if model.trail.page == .playlist(playlist) { model.choose(.tag(.playlists)) }
    }

    private func sortEntry(_ key: UInt8, _ name: String) -> MenuEntry {
        let name = model.words(name)
        return MenuEntry(title: name) { sort(key, name) }
    }

    /// Sorts the stored playlist, again by the same column from the other end.
    private func sort(_ key: UInt8, _ name: String) {
        let words = model.words, down = sorted == key && !descending
        Task {
            guard await Dialog.ask(words("Playlist_SortTitle"), words(down ? "Playlist_SortTextDescending" : "Playlist_SortText", name),
                                   primary: words("Playlist_SortPrimary"), cancel: words("Playlist_Cancel"))
            else { return }
            (sorted, descending) = (key, down)
            _ = await store?.edit(.Sort, reading: true) {
                $0.key = .init(rawValue: key)!
                $0.descending = down
            }
        }
    }
}

/// Where rows moved one place up or down go, gathered together; nothing when they are there already.
func steppedTarget(_ indexes: IndexSet, _ by: Int, of total: Int) -> Int? {
    guard let first = indexes.first, let last = indexes.last else { return nil }
    let together = last - first + 1 == indexes.count
    if by < 0 { return together && first == 0 ? nil : max(0, first - 1) }
    return together && last == total - 1 ? nil : min(total, last + 2)
}

/// Which other albums are the same as one, and which of them gives the name and the cover.
struct MergeSheet: View {
    let model: AppModel
    let merging: Merging
    @State private var choices: [Choice]?
    @State private var chosen: Set<Int64> = []
    @State private var main: Int64 = 0
    @State private var query = ""
    @State private var found: [Choice] = []
    @Environment(\.look) private var look

    private struct Choice: Identifiable, Equatable {
        let id: Int64
        let text: String
        var folder = ""
    }

    var body: some View {
        let words = model.words
        VStack(alignment: .leading, spacing: 12) {
            Text(words("Library_MergeTitle", merging.title)).font(TextStyle.subtitle.font).accessibilityAddTraits(.isHeader)
            if let choices {
                Text(words(choices.isEmpty ? "Library_MergeNone" : "Library_MergeNote")).fixedSize(horizontal: false, vertical: true)
                ScrollView {
                    VStack(alignment: .leading, spacing: 4) { ForEach(choices) { row($0) } }.frame(maxWidth: .infinity, alignment: .leading)
                }
                .frame(maxHeight: choices.isEmpty ? 0 : 300)
                .accessibilityLabel(words("Library_MergeChoices"))
                Text(words("Library_MergeSearchLabel"))
                TextField(words("Library_MergeSearch"), text: $query).textFieldStyle(.roundedBorder)
                    .accessibilityLabel(words("Library_MergeSearchLabel"))
                ForEach(found) { album in
                    Button { add(album) } label: { Text(album.text).lineLimit(1).frame(maxWidth: .infinity, minHeight: 28, alignment: .leading).padding(.horizontal, 8) }
                        .buttonStyle(SubtleButtonStyle())
                }
                Picker(words("Library_MergeKeep"), selection: $main) {
                    Text(merging.title).tag(merging.id)
                    ForEach(choices.filter { chosen.contains($0.id) }) { Text($0.text).tag($0.id) }
                }
                .textTint()
            } else {
                ProgressView()
            }
            HStack(spacing: 8) {
                Spacer()
                Button(words("Reset_Cancel")) { model.merging = nil }.buttonStyle(FilledButtonStyle()).keyboardShortcut(.cancelAction)
                Button(words("Library_MergePrimary"), action: merge).buttonStyle(FilledButtonStyle(accent: true)).disabled(chosen.isEmpty)
            }
        }
        .padding(24)
        .frame(width: 520)
        .font(TextStyle.body.font)
        .foregroundStyle(look.color(.textFillColorPrimary))
        .background(look.color(.solidBackgroundFillColorBase))
        .task {
            main = merging.id
            let likely = (try? await model.link?.read { [id = merging.id] in $0.mergeCandidates(id, $1) }) ?? []
            choices = likely.map { Choice(id: $0.album.id, text: text($0.album.title, $0.album.artist, $0.album.tracks), folder: String($0.folder)) }
        }
        .task(id: query) {
            guard query.count >= 2, let link = model.link,
                  let answer = try? await link.read({ [query] in $0.searchLibrary(std.string(query), 0, 10, .init(from: nil), false, $1) })
            else { return found = [] }
            found = answer.albums.filter { $0.id != merging.id }.map { Choice(id: $0.id, text: text($0.title, $0.artist, 0)) }
        }
    }

    private func row(_ album: Choice) -> some View {
        Toggle(isOn: Binding(get: { chosen.contains(album.id) }, set: { on in
            if on { chosen.insert(album.id) } else { chosen.remove(album.id) }
            if !on, main == album.id { main = merging.id }
        })) {
            HStack(spacing: 12) {
                SmallCover(model: model, album: album.id).padding(.leading, 8)
                VStack(alignment: .leading, spacing: 0) {
                    Text(album.text).lineLimit(1)
                    if !album.folder.isEmpty {
                        Text(album.folder).lineLimit(1).font(TextStyle.caption.font).foregroundStyle(look.color(.textFillColorSecondary))
                    }
                }
            }
        }
        .toggleStyle(.checkbox)
    }

    private func text(_ title: std.string, _ artist: std.string, _ tracks: Int64) -> String {
        String(title) + (artist.empty() ? "" : " — " + String(artist)) + (tracks == 0 ? "" : " · " + model.words.counted("Library_Tracks", Int(tracks)))
    }

    /// An album found by the search, with its track count and folder once they are read.
    private func add(_ album: Choice) {
        query = ""
        chosen.insert(album.id)
        guard choices?.contains(where: { $0.id == album.id }) == false else { return }
        choices?.append(album)
        Task {
            guard let detail = try? await model.link?.read({ $0.album(album.id, $1) }) else { return }
            let folder = detail.tracks.first.map { pathParts(String($0.path)).dropLast().suffix(2).joined(separator: " › ") } ?? ""
            let told = Choice(id: album.id, text: text(detail.album.title, detail.album.artist, detail.album.tracks), folder: folder)
            if let index = choices?.firstIndex(of: album) { choices?[index] = told }
        }
    }

    private func merge() {
        let others = chosen.union([merging.id]).subtracting([main]), main = main
        let title = choices?.first { $0.id == main }?.text ?? merging.title
        model.merging = nil
        Task {
            await model.fix("Library_MergedDone", { $0.mergeAlbums(main, Bridge.Ids(Array(others))) })
            // The album merged away has no page any more.
            if case .album(let shown, _) = model.trail.page, others.contains(shown) {
                model.goBack()
                model.open(.album(main, title: title))
            }
        }
    }
}

private struct SmallCover: View {
    let model: AppModel
    let album: Int64
    @State private var cover: CGImage?
    @Environment(\.look) private var look

    var body: some View {
        ZStack {
            look.color(.controlFillColorSecondary)
            if let cover { Image(decorative: cover, scale: 1).resizable().scaledToFill() }
        }
        .frame(width: 40, height: 40).clipped()
        .task { cover = await model.artwork.image(.album(album)) }
    }
}
