// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI

/// The page shown.
struct PageView: View {
    let model: AppModel

    var body: some View {
        Group {
            if model.opening != .open {
                VStack(alignment: .leading, spacing: 8) {
                    PageTitle(text: title)
                    if model.opening == .waiting { ProgressView() }
                }
            } else {
                page.id(key)
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .padding(EdgeInsets(top: 24, leading: 32, bottom: 16, trailing: 32))
    }

    /// A page of its own for each place, whatever its title.
    private var key: String {
        if case .album(let id, _) = model.trail.page { "album \(id)" } else { "\(model.trail.page)" }
    }

    @ViewBuilder private var page: some View {
        switch model.trail.page {
        case .tag(.home): HomePage(model: model)
        case .listening: ListeningPage(model: model)
        case .tag(.playlists): PlaylistsPage(model: model)
        case .playlist(let id): PlaylistPage(model: model, playlist: id)
        case .album(let id, let title): AlbumPage(model: model, album: id, title: title)
        case .person(let person): PersonPage(model: model, person: person)
        case .search(let query): SearchPage(model: model, query: query)
        case .tag(.health): HealthPage(model: model)
        case .tag(.folders): Placeholder(model: model, title: title) // MAC-R22
        case .tag, .tracks, .albums, .genre, .year, .recentlyPlayed, .recentlyAdded, .played: ListPage(model: model, page: model.trail.page)
        }
    }

    private var title: String {
        if case .tag(let tag) = model.trail.page { model.words(tag.title) } else { "" }
    }
}

private struct Placeholder: View {
    let model: AppModel
    let title: String
    @Environment(\.look) private var look

    var body: some View {
        VStack(alignment: .leading, spacing: MainWindowSize.PlaceholderPanel.spacing) {
            PageTitle(text: title)
            Text(model.words("Placeholder_Text.Text")).foregroundStyle(look.color(.textFillColorSecondary))
        }
    }
}

struct PageTitle: View {
    let text: String
    var lines = 1

    var body: some View {
        Text(text).font(TextStyle.title.font).lineLimit(lines).help(text).accessibilityAddTraits(.isHeader)
    }
}

/// WinUI's hyperlink button.
struct LinkButton: View {
    let text: String
    let act: () -> Void
    @Environment(\.look) private var look

    init(_ text: String, _ act: @escaping () -> Void) { (self.text, self.act) = (text, act) }

    var body: some View {
        Button(action: act) {
            Text(text).foregroundStyle(look.color(.accentTextFillColorPrimary)).padding(.horizontal, 11).frame(height: 32)
        }
        .buttonStyle(SubtleButtonStyle())
    }
}

/// An icon and words, as the pages' buttons have them.
struct IconLabel: View {
    let icon: Icon
    let text: String

    var body: some View {
        HStack(spacing: 8) {
            icon.text(size: 14).accessibilityHidden(true)
            Text(text)
        }
    }
}

struct IconButton: View {
    let icon: Icon
    let name: String
    var accent = false
    let act: () -> Void

    var body: some View {
        Button(action: act) { icon.text(size: 16) }.buttonStyle(FilledButtonStyle(accent: accent)).accessibilityLabel(name).help(name)
    }
}

private struct GoToPlayingButton: View {
    let model: AppModel

    var body: some View {
        IconButton(icon: .location, name: model.words("Library_GoToPlaying.ToolTipService.ToolTip")) { model.goToPlaying() }
            .disabled(model.playing.file == 0)
    }
}

private struct FavoriteButton: View {
    let on: Bool
    let name: String
    let act: () -> Void

    var body: some View {
        IconButton(icon: on ? .heartFilled : .heart, name: name, accent: on, act: act).accessibilityAddTraits(on ? .isSelected : [])
    }
}

/// An artist credit, every known name in it opening its artist.
private struct CreditText: View {
    let model: AppModel
    let parts: [CreditPart]
    let rest: String
    @Environment(\.look) private var look

    var body: some View {
        // Links within one text wrap as a sentence does.
        var text = AttributedString()
        for (index, part) in parts.enumerated() {
            var run = AttributedString(part.text)
            if part.opens {
                run.link = URL(string: "camel-artist:\(index)")
                run.foregroundColor = look.color(.accentTextFillColorPrimary)
            }
            text += run
        }
        return Text(text + AttributedString(rest))
            .foregroundStyle(look.color(.textFillColorSecondary))
            .environment(\.openURL, OpenURLAction { url in
                if let index = Int(url.absoluteString.dropFirst("camel-artist:".count)) { model.open(parts[index].text) }
                return .handled
            })
    }
}

extension View {
    /// Reads at once, again every three seconds while the page shows, and whenever the library was changed here.
    func rereading(_ model: AppModel, _ read: @escaping @MainActor () async -> Void) -> some View {
        task(id: model.reloads) {
            while !Task.isCancelled {
                await read()
                try? await Task.sleep(for: .seconds(3))
            }
        }
    }
}

extension AppModel {
    /// Each credit split into the names that open an artist and the text between.
    func creditParts(_ credits: [String]) async -> [String: [CreditPart]] {
        guard let link, !credits.isEmpty else { return [:] }
        let found = (try? await link.read { $0.creditParts(Bridge.Texts(credits.map { std.string($0) }), $1) }) ?? []
        let parts = found.map { $0.map { CreditPart(text: String($0.text), opens: $0.name) } }
        return Dictionary(zip(credits, parts)) { first, _ in first }
    }
}

// MARK: - Whole lists

/// A whole list of the library: albums, artists, composers or tracks, as rows or as cards.
private struct ListPage: View {
    enum Kind { case albums, tracks, artists, composers, genres, years }

    let model: AppModel
    let page: Page
    @State private var rows: RowStore?
    @State private var favoritesOnly = false
    @State private var initials: [String: Int]?
    @Environment(\.look) private var look

    private var kind: Kind {
        switch page {
        case .tag(.artists), .tag(.favoriteArtists), .played(.topArtists, _): .artists
        case .tag(.genres): .genres
        case .tag(.years): .years
        case .tag(.composers): .composers
        case .tag(.tracks), .tracks, .played(.topTracks, _), .played(.history, _): .tracks
        case .tag(let tag) where tag.smart != nil: .tracks
        default: .albums
        }
    }
    private var people: Bool { kind == .artists || kind == .composers }
    private var played: Bool { if case .played = page { true } else { false } }
    /// The smart lists and those behind Home's and Listening's View all keep their own order.
    private var own: Bool {
        if case .tag(let tag) = page { return PageTag.smart.contains(tag) }
        return played || page == .recentlyPlayed || page == .recentlyAdded
    }
    private var sortable: Bool { !own && (kind == .albums || kind == .tracks) }
    /// Has Play all, Shuffle and Save as playlist.
    private var smart: Bool { if case .tag(let tag) = page { tag.smart != nil || tag == .favoriteAlbums } else { false } }
    private var grid: Bool {
        kind == .albums || !own && (kind == .artists && model.settings.artistGrid || kind == .composers && model.settings.composerGrid)
    }

    private struct Order: Equatable {
        let albums: Server.AlbumSort, albumsDown: Bool, tracks: Server.TrackSort, tracksDown: Bool, favorites: Bool
        let language: String?
    }

    private var order: Order {
        let order = model.settings.libraryOrder
        return Order(albums: order.albumSort, albumsDown: order.albumsDescending, tracks: order.trackSort,
                     tracksDown: order.tracksDescending, favorites: favoritesOnly, language: model.words.language)
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(alignment: .center, spacing: 8) {
                VStack(alignment: .leading, spacing: 0) {
                    PageTitle(text: title, lines: 2)
                    if !detail.isEmpty { Text(detail).foregroundStyle(look.color(.textFillColorSecondary)) }
                }
                Spacer(minLength: 12)
                controls
            }
            if smart, let rows { actions(rows) }
            if kind == .tracks {
                ColumnHeader(model: model, style: played ? .played : .tracks, marks: !played, sorted: model.settings.libraryOrder.tracks.rawValue,
                             descending: order.tracksDown, sort: sortable ? { sortTracks($0) } : nil)
            }
            if let rows {
                if !rows.loaded {
                    ProgressView().accessibilityLabel(model.words("Library_Loading.AutomationProperties.Name"))
                } else if rows.total == 0 {
                    Text(empty).foregroundStyle(look.color(.textFillColorSecondary))
                }
                HStack(spacing: 8) {
                    list(rows)
                    if let initials { JumpBar(model: model, offsets: initials) { model.show($0) } }
                }
            }
        }
        .onChange(of: order, initial: true) { rows = model.listing(page, order: model.settings.libraryOrder, favoritesOnly: favoritesOnly) }
        .rereading(model) {
            rows?.refresh()
            await readInitials()
        }
        .onChange(of: order) { Task { await readInitials() } }
    }

    private var title: String {
        switch page {
        case .tag(let tag): model.words(tag.title)
        case .tracks(let person), .albums(let person, _): person.name
        case .genre(let name), .year(let name): name
        case .recentlyPlayed: model.words("Home_RecentlyPlayed.Text")
        case .played(let list, let choice): model.words(list.title) + " · " + model.words(choice.period.title)
        default: model.words("Home_RecentlyAdded.Text")
        }
    }

    private var detail: String {
        if case .albums(_, let guest) = page { return model.words(guest ? "Artist_AppearsOn" : "Search_Albums") }
        if case .genre = page { return model.words(PageTag.genres.title) }
        if case .year = page { return model.words(PageTag.years.title) }
        guard let rows, rows.loaded, !own else { return "" }
        let key = switch kind {
        case .albums: "Library_Albums"
        case .tracks: "Library_Tracks"
        case .artists: "Search_ArtistCount"
        case .composers: "Library_ComposerCount"
        case .genres: "Library_GenreCount"
        case .years: "Library_YearCount"
        }
        return model.words.counted(key, rows.total)
    }

    private var empty: String {
        if played { return model.words("Home_NoPlaysInPeriod.Text") }
        if favoritesOnly || smart || page == .tag(.favoriteArtists) { return model.words("Smart_Empty") }
        if model.roots.isEmpty { return model.words("Library_Empty.Text") }
        let key = switch kind {
        case .albums: page == .recentlyPlayed ? "Home_NoPlays.Text" : "Library_AlbumsPending"
        case .tracks: "Library_TracksPending"
        case .artists: "Library_ArtistsPending"
        case .composers: "Library_ComposersNone"
        case .genres: "Library_GenresNone"
        case .years: "Library_YearsNone"
        }
        return model.words(key)
    }

    @ViewBuilder private var controls: some View {
        let words = model.words
        if sortable {
            let albums = kind == .albums
            let keys = ["Title", "Artist"] + (albums ? ["Year", "Added"] : ["Album", "Year", "Duration", "Added"])
            let chosen = Int(albums ? model.settings.libraryOrder.albums.rawValue : model.settings.libraryOrder.tracks.rawValue)
            MenuButton(style: FilledButtonStyle()) {
                keys.enumerated().map { index, key in
                    MenuEntry(title: words("Library_Sort" + key), checked: index == chosen) {
                        model.change {
                            if albums { $0.libraryOrder.albums = .init(rawValue: UInt8(index))! }
                            else { $0.libraryOrder.tracks = .init(rawValue: UInt8(index))! }
                        }
                    }
                }
            } label: {
                HStack {
                    Text(words("Library_Sort" + keys[chosen]))
                    Spacer(minLength: 8)
                    Icon.chevronDown.text(size: 10).accessibilityHidden(true)
                }
                .frame(width: 136)
            }
            .accessibilityLabel("\(words("Library_SortCombo.AutomationProperties.Name")): \(words("Library_Sort" + keys[chosen]))")
            let down = albums ? order.albumsDown : order.tracksDown
            let says = words(orderWords(keys[chosen], down, albums: albums))
            Button {
                model.change { if albums { $0.libraryOrder.albumsDescending.toggle() } else { $0.libraryOrder.tracksDescending.toggle() } }
            } label: { IconLabel(icon: down ? .chevronDown : .chevronUp, text: says) }
                .buttonStyle(FilledButtonStyle())
                .accessibilityLabel(words("Library_OrderButton", says))
                .help(words("Library_ReverseOrder"))
        }
        if people, !own {
            Button { favoritesOnly.toggle() } label: {
                IconLabel(icon: favoritesOnly ? .heartFilled : .heart, text: words("Library_FavoritesOnly.Text"))
            }
            .buttonStyle(FilledButtonStyle(accent: favoritesOnly))
            .accessibilityAddTraits(favoritesOnly ? .isSelected : [])
            IconButton(icon: grid ? .textBulletListLtr : .grid, name: words(grid ? "Library_ShowList" : "Library_ShowGrid")) {
                model.change { if kind == .artists { $0.artistGrid.toggle() } else { $0.composerGrid.toggle() } }
            }
        }
        GoToPlayingButton(model: model)
    }

    private func actions(_ rows: RowStore) -> some View {
        let words = model.words, albums = kind == .albums
        return HStack(spacing: 8) {
            Button { model.play(all: rows, albums: albums, shuffled: false) } label: { IconLabel(icon: .play, text: words("Smart_PlayAll.Text")) }
                .buttonStyle(FilledButtonStyle(accent: true))
            Button { model.play(all: rows, albums: albums, shuffled: true) } label: {
                IconLabel(icon: .arrowShuffle, text: words("Smart_Shuffle.Text"))
            }
            .buttonStyle(FilledButtonStyle())
            Button { model.save(all: rows, albums: albums, named: title) } label: { IconLabel(icon: .folderAdd, text: words("Smart_Save.Text")) }
                .buttonStyle(FilledButtonStyle())
        }
    }

    private func orderWords(_ key: String, _ down: Bool, albums: Bool) -> String {
        switch key {
        // Albums run from the newest, tracks from the oldest.
        case "Year", "Added": down == albums ? "Library_OrderOldest" : "Library_OrderNewest"
        case "Duration": down ? "Library_OrderLongest" : "Library_OrderShortest"
        default: down ? "Library_OrderZA" : "Library_OrderAZ"
        }
    }

    private func sortTracks(_ key: UInt8) {
        model.change {
            $0.libraryOrder.tracksDescending = $0.libraryOrder.tracks.rawValue == key && !$0.libraryOrder.tracksDescending
            $0.libraryOrder.tracks = .init(rawValue: key)!
        }
    }

    @ViewBuilder private func list(_ rows: RowStore) -> some View {
        if grid {
            CoverWall(model: model, rows: rows, round: people, name: title, reveal: model.reveal, open: open) { row, indexes in
                people && row.value.isEmpty ? nil : NSMenu(people ? model.personMenu(row, rows, indexes) : model.cardMenu(row, rows, indexes))
            }
            .id(people)
            // The covers stand under the title, not their cards.
            .padding(.leading, -CardView.padding)
        } else {
            RowTable(model: model, rows: rows, style: people ? .groups : played ? .played : .tracks, name: title, reveal: model.reveal, actions: RowActions(
                open: { _, row in if kind == .tracks { model.play(row) } else { open(row) } },
                menu: { row, indexes in
                    if people { return row.value.isEmpty ? nil : NSMenu(model.personMenu(row, rows, indexes)) }
                    if kind != .tracks { return row.value.isEmpty ? nil : NSMenu(model.groupMenu(rows, indexes, years: kind == .years)) }
                    return NSMenu(model.trackMenu(Selection(store: rows, indexes: indexes)))
                },
                heart: { model.heart($0, in: rows) }))
        }
    }

    private func open(_ row: Row) {
        switch kind {
        case .albums, .tracks: model.open(.album(row.id, title: row.title))
        case _ where row.value.isEmpty: break
        case .genres: model.open(.genre(row.value))
        case .years: model.open(.year(row.value))
        case .artists, .composers: model.open(row.value, composer: row.composer)
        }
    }

    /// Whole lists in a name order have the jump bar.
    private func readInitials() async {
        let order = order
        guard let link = model.link, !favoritesOnly, !own, case .tag = page,
              people || kind == .genres || kind == .albums && (order.albums == .Title || order.albums == .Artist)
        else { return initials = nil }
        let field: Server.LibraryGroupField = kind == .composers ? .Composer : kind == .genres ? .Genre : .Artist, albums = kind == .albums
        let found = try? await link.read {
            albums ? $0.albumInitials(order.albums, order.albumsDown, $1) : $0.groupInitials(field, $1)
        }
        guard let found, order == self.order else { return }
        let offsets = Dictionary(found.map { (String($0.label), Int($0.offset)) }) { first, _ in first }
        if offsets != initials { initials = offsets }
    }
}

extension AppModel {
    /// The rows of a whole list, read as they are shown.
    func listing(_ page: Page, order: camel.LibraryOrder, favoritesOnly: Bool) -> RowStore? {
        guard let link else { return nil }
        let words = words, filter = page.filter
        func groups(_ field: Server.LibraryGroupField) -> RowStore {
            RowStore { offset, limit, revision in
                let page = try await link.read { $0.groups(field, favoritesOnly, Int64(offset), Int64(limit), .init(from: revision), $1) }
                return RowPage(page, words)
            }
        }
        func albums(_ sort: Server.AlbumSort, _ down: Bool) -> RowStore {
            RowStore { offset, limit, revision in
                let page = try await link.read {
                    $0.albums(sort, down, filter.value, Int64(offset), Int64(limit), .init(from: revision), $1)
                }
                return RowPage(page, words)
            }
        }
        switch page {
        case .tag(.artists): return groups(.Artist)
        case .tag(.composers): return groups(.Composer)
        case .tag(.genres): return groups(.Genre)
        case .tag(.years): return groups(.Year)
        case .tag(.favoriteArtists):
            return RowStore { offset, limit, revision in
                let page = try await link.read { $0.favoriteArtists(Int64(offset), Int64(limit), .init(from: revision), $1) }
                return RowPage(revision: page.revision, total: Int(page.total), rows: page.groups.map(words.favoriteRow))
            }
        case .tag(.favoriteAlbums):
            return RowStore { offset, limit, revision in
                RowPage(try await link.read { $0.favoriteAlbums(Int64(offset), Int64(limit), .init(from: revision), $1) }, words)
            }
        case .tag(let tag) where tag.smart != nil:
            let list = tag.smart!
            return RowStore { offset, limit, revision in
                RowPage(try await link.read { $0.smartTracks(list, Int64(offset), Int64(limit), .init(from: revision), $1) }, words)
            }
        case .tag(.tracks), .tracks:
            let sort = order.trackSort, down = order.tracksDescending
            return RowStore { offset, limit, revision in
                let page = try await link.read {
                    $0.trackRows(sort, down, filter.value, Int64(offset), Int64(limit), .init(from: revision), $1)
                }
                return RowPage(page, words)
            }
        case .recentlyPlayed:
            return RowStore { offset, limit, _ in
                RowPage(try await link.read { $0.recentAlbums(Int64(offset), Int64(limit), $1) }, words)
            }
        case .recentlyAdded: return albums(.Added, false)
        case .played(let list, let choice): return played(list, choice)
        default: return albums(order.albumSort, order.albumsDescending)
        }
    }
}

/// The names over a list's columns, which sort it where `sort` is given; dragging the line between two sizes them in every
/// track list.
struct ColumnHeader: View {
    let model: AppModel
    var style = RowStyle.tracks
    var marks = true
    /// Server.TrackSort's numbers: title, artist, album, duration.
    var keys: [UInt8] = [0, 1, 2, 4]
    var album = true
    var sorted: UInt8?
    var descending = false
    var more: (() -> [MenuEntry])?
    var sort: ((UInt8) -> Void)?
    @Environment(\.look) private var look
    @State private var from: [CGFloat]?

    private static let names = ["Title", "Artist", "Album", "Duration"]

    var body: some View {
        GeometryReader { room in
            let layout = ColumnLayout(width: room.size.width, height: 32, columns: model.columns, style: style,
                                      heart: marks ? style.heart : 0, trailing: style.trailing)
            let frames = [layout.title, layout.artist, layout.album, layout.trailing]
            ZStack(alignment: .topLeading) {
                ForEach(0..<4, id: \.self) { index in
                    if index != 2 || album {
                        name(index).frame(width: frames[index].width, height: 32, alignment: index == 3 ? .trailing : .leading)
                            .offset(x: frames[index].minX)
                    }
                }
                ForEach(0..<(album ? 2 : 1), id: \.self) { divider($0, frames.map(\.width)).offset(x: frames[$0].maxX) }
            }
        }
        .frame(height: 32)
    }

    @ViewBuilder private func name(_ index: Int) -> some View {
        let words = model.words, text = words("Library_Sort" + Self.names[index])
        if let sort {
            let on = sorted == keys[index]
            HStack(spacing: 4) {
                Button { sort(keys[index]) } label: {
                    HStack(spacing: 4) {
                        Text(text).lineLimit(1)
                        if on { (descending ? Icon.chevronDown : .chevronUp).text(size: 10) }
                    }
                    .font(TextStyle.caption.font).foregroundStyle(look.color(.textFillColorSecondary))
                    .padding(.horizontal, 4).frame(height: 24)
                }
                .buttonStyle(SubtleButtonStyle())
                .padding(index == 3 ? .trailing : .leading, more == nil || index < 3 ? -4 : 0)
                .accessibilityLabel(on ? words(descending ? "Library_SortedDescending" : "Library_SortedAscending", text) : text)
                if index == 3, let more {
                    MenuButton(style: SubtleButtonStyle(), entries: more) {
                        Icon.arrowSort.text(size: 14).frame(width: 24, height: 24)
                    }
                    .accessibilityLabel(words("Playlist_SortMore")).help(words("Playlist_SortMore"))
                }
            }
        } else {
            Text(text).lineLimit(1).font(TextStyle.caption.font).foregroundStyle(look.color(.textFillColorSecondary))
        }
    }

    private func divider(_ left: Int, _ widths: [CGFloat]) -> some View {
        let words = model.words
        func step(_ by: CGFloat) { if let next = Columns.moved(Array(widths.prefix(3)), left, by: by) { model.keep(next) } }
        return Rectangle().fill(look.color(.dividerStrokeColorDefault)).frame(width: 1, height: 16)
            .frame(width: ColumnLayout.spacing, height: 32)
            .contentShape(Rectangle())
            .onHover { if $0 { NSCursor.resizeLeftRight.push() } else { NSCursor.pop() } }
            .onTapGesture(count: 2) { model.keep(Columns()) }
            .gesture(DragGesture(minimumDistance: 2, coordinateSpace: .global).onChanged { drag in
                if from == nil { from = Array(widths.prefix(3)) }
                if let next = Columns.moved(from!, left, by: drag.translation.width) { model.dragged = next }
            }.onEnded { _ in
                from = nil
                if let columns = model.dragged { model.keep(columns) }
            })
            .focusable()
            .onKeyPress(.leftArrow) { step(-16); return .handled }
            .onKeyPress(.rightArrow) { step(16); return .handled }
            .onKeyPress(.home) { model.keep(Columns()); return .handled }
            .accessibilityElement()
            .accessibilityLabel(words("Columns_Divider", words("Library_Sort" + Self.names[left]), words("Library_Sort" + Self.names[left + 1])))
            .accessibilityHint(words("Columns_DividerHelp"))
            .accessibilityAdjustableAction { step($0 == .increment ? 16 : -16) }
    }
}

// MARK: - Home

private struct HomePage: View {
    let model: AppModel
    @State private var counts = ""
    @State private var played: [Row]?
    @State private var added: [Row] = []
    @State private var month: ListeningCard.Month?
    @State private var revision: UInt64?
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words
        ScrollView {
            VStack(alignment: .leading, spacing: 12) {
                PageTitle(text: words("Home_Title.Text"))
                Text(counts).foregroundStyle(look.color(.textFillColorSecondary))
                if let played {
                    if played.isEmpty {
                        Text(words("Home_RecentlyPlayed.Text")).font(TextStyle.subtitle.font).accessibilityAddTraits(.isHeader)
                        Text(words("Home_NoPlays.Text")).foregroundStyle(look.color(.textFillColorSecondary))
                    } else {
                        CardRow(model: model, title: words("Home_RecentlyPlayed.Text"), cards: played, fitted: true) { model.open(.recentlyPlayed) }
                    }
                    if !added.isEmpty {
                        CardRow(model: model, title: words("Home_RecentlyAdded.Text"), cards: added, fitted: true) { model.open(.recentlyAdded) }
                    }
                    ListeningCard(model: model, month: month).padding(.top, 12)
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(EdgeInsets(top: 0, leading: CardView.padding, bottom: 24, trailing: 16))
        }
        .padding(.leading, -CardView.padding)
        .rereading(model, read)
    }

    private func read() async {
        guard let link = model.link else { return }
        do {
            let words = model.words
            let recent = try await link.read { $0.recentAlbums(0, 30, $1) }
            let newest = try await link.read { $0.albums(.Added, false, .init(), 0, 30, .init(from: nil), $1) }
            let tracks = try await link.read { $0.trackRows(.Title, false, .init(), 0, 1, .init(from: nil), $1) }.total
            let artists = try await link.read { $0.groups(.Artist, false, 0, 1, .init(from: nil), $1) }.total
            let next = model.roots.isEmpty && tracks == 0 ? words("Library_Empty.Text") : [
                words.counted("Library_Albums", Int(newest.total)), words.counted("Library_Tracks", Int(tracks)),
                words.counted("Search_ArtistCount", Int(artists)),
            ].joined(separator: " · ")
            let rows = (recent.albums.map(words.row), newest.albums.map(words.row))
            if next != counts { counts = next }
            if rows.0 != played { played = rows.0 }
            if rows.1 != added { added = rows.1 }
            guard revision != newest.revision else { return }
            var query = Period.month.query
            (query.topLimit, query.historyLimit) = (1, 0)
            let asked = Handed(value: query)
            let found = try await link.read { $0.playStatistics(asked.value, $1) }
            month = .init(ms: found.overview.listenedMs, plays: found.overview.plays,
                          album: words.rows(.topAlbums, found, byTime: found.overview.plays == 0).first)
            revision = newest.revision
        } catch {}
    }
}

// MARK: - An album

private struct AlbumPage: View {
    let model: AppModel
    let album: Int64
    let title: String
    @State private var shown: Shown?
    @State private var rows = RowStore()
    @State private var favorite = false
    @State private var cover: CGImage?
    @Environment(\.look) private var look

    private struct Badge: Equatable { let text: String, tracks: Int }

    private struct Shown: Equatable {
        let revision: UInt64
        let title: String
        let credit: [CreditPart]
        let info: String
        let badges: [Badge]
        let oneArtist: Bool
        let paths: [String]
    }

    var body: some View {
        RowTable(model: model, rows: rows, style: .tracks, name: shown?.title ?? title, reveal: model.reveal, actions: RowActions(
            open: { index, _ in if let paths = shown?.paths { model.queue(.QueueReplace, paths, from: index) } },
            menu: { _, indexes in NSMenu(model.albumTrackMenu(Selection(store: rows, indexes: indexes), title: shown?.title ?? title)) },
            heart: { model.heart($0, in: rows) },
            artist: { model.open($0) }), header: AnyView(header))
            .rereading(model, read)
            .task { cover = await model.artwork.image(.album(album)) }
            .onChange(of: model.sought) { seek() }
    }

    private var header: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(alignment: .center, spacing: LibraryViewSize.DetailCoverFrame.margin.trailing) {
                Group {
                    if let cover {
                        Image(decorative: cover, scale: 1).resizable().interpolation(.high).scaledToFill()
                    } else {
                        Icon.album.text(size: 40).opacity(0.4).frame(maxWidth: .infinity, maxHeight: .infinity)
                            .background(look.color(.controlFillColorSecondary))
                    }
                }
                .frame(width: LibraryViewSize.DetailCover.width, height: LibraryViewSize.DetailCover.height)
                .clipShape(RoundedRectangle(cornerRadius: LibraryViewSize.DetailCoverFrame.cornerRadius))
                .accessibilityHidden(true)
                VStack(alignment: .leading, spacing: 8) {
                    PageTitle(text: shown?.title ?? title, lines: 2)
                    if let shown {
                        CreditText(model: model, parts: shown.credit, rest: shown.info)
                        if !shown.badges.isEmpty { badges(shown.badges) }
                    }
                    actions
                }
                Spacer(minLength: 0)
                GoToPlayingButton(model: model).frame(maxHeight: .infinity, alignment: .top)
            }
            .fixedSize(horizontal: false, vertical: true)
            if shown?.oneArtist == false { ColumnHeader(model: model, album: false) }
        }
        .padding(.bottom, 8)
    }

    private func badges(_ badges: [Badge]) -> some View {
        HStack(spacing: 8) {
            ForEach(Array(badges.enumerated()), id: \.offset) { _, badge in
                Text(badge.text).font(TextStyle.caption.font).padding(.horizontal, 8).padding(.vertical, 2)
                    .background(look.color(.controlFillColorSecondary), in: RoundedRectangle(cornerRadius: 10))
                    .overlay { RoundedRectangle(cornerRadius: 10).strokeBorder(look.color(.controlStrokeColorDefault)) }
                    .help(badges.count > 1 ? model.words.counted("Library_Tracks", badge.tracks) : "")
            }
        }
    }

    private var actions: some View {
        let words = model.words, whole = Selection(store: RowStore([Row(id: album)]), indexes: [0])
        return HStack(spacing: 8) {
            HStack(spacing: 1) {
                Button { model.queue(.QueueReplace, shown?.paths ?? []) } label: { IconLabel(icon: .play, text: words("Library_PlayButton.Text")) }
                    .buttonStyle(FilledButtonStyle(accent: true))
                    .help(words("Library_PlayAlbum.ToolTipService.ToolTip"))
                MenuButton(style: FilledButtonStyle(accent: true)) {
                    [MenuEntry(title: words("Library_PlayAlbumNext.Text"), icon: .next) { model.queue(.QueuePlayNext, shown?.paths ?? []) },
                     MenuEntry(title: words("Library_AddAlbum.Text"), icon: .add) { model.queue(.QueueAdd, shown?.paths ?? []) },
                     .separator]
                        + model.playlistEntries(whole, \.albumSource) + [.separator] + model.albumEntries(album, shown?.title ?? title)
                } label: { Icon.chevronDown.text(size: 10) }
                    .accessibilityLabel(words("Mac_MoreActions")).help(words("Mac_MoreActions"))
            }
            .disabled(shown == nil)
            FavoriteButton(on: favorite, name: words("Marks_AlbumFavoriteButton.ToolTipService.ToolTip")) {
                favorite.toggle()
                model.setFavorite(favorite, albums: [album])
                rows.mark(rows.all.map(\.file), favorite: favorite)
            }
        }
    }

    private func read() async {
        guard let link = model.link, let detail = try? await link.read({ [album] in $0.album(album, $1) }) else { return }
        guard detail.revision != shown?.revision else { return }
        let words = model.words, about = detail.album
        let merged = (try? await link.read { [album] bridge, _ in bridge.albumFixes(album) })?.merged ?? 0
        let artist = String(about.artist)
        var credits = [artist]
        for track in detail.tracks where !credits.contains(String(track.artist)) { credits.append(String(track.artist)) }
        let parts = await model.creditParts(credits)
        guard !Task.isCancelled else { return }
        var info = about.year > 0 ? ["\(about.year)"] : []
        info += [words.counted("Library_Tracks", Int(about.tracks)), clock(about.durationMs)]
        if merged > 0 { info.append(words.counted("Library_MergedFrom", Int(merged) + 1)) }
        let next = words.albumRows(detail, credits: parts)
        favorite = about.favorite
        shown = Shown(
            revision: detail.revision, title: words.row(about).title,
            credit: artist.isEmpty ? [] : parts[artist] ?? [CreditPart(text: artist, opens: false)],
            info: (artist.isEmpty ? "" : " · ") + info.joined(separator: " · "),
            badges: detail.formats.map { Badge(text: String(Bridge.formatLabel($0)), tracks: Int($0.tracks)) }.filter { !$0.text.isEmpty },
            oneArtist: next.allSatisfy { $0.subtitle.isEmpty }, paths: next.map(\.value))
        if next != rows.all { rows.all = next }
        seek()
    }

    /// Brings the playing track asked for into view.
    private func seek() {
        guard model.sought != 0, let index = rows.all.firstIndex(where: { $0.file == model.sought }) else { return }
        model.sought = 0
        model.show(index, select: true)
    }
}

// MARK: - An artist or a composer

private struct PersonPage: View {
    let model: AppModel
    let person: Person
    @State private var shown: Shown?
    @State private var rows = RowStore()
    @State private var favorite = false
    @State private var picture: CGImage?
    @State private var about: Server.ArtistPicture?
    @State private var refused = false
    @State private var failure = ""
    @Environment(\.look) private var look

    private struct Shown: Equatable {
        let revision: UInt64
        let tracks: Int
        let own, guest: [Row]
        let owns, guests: Int
    }

    var body: some View {
        RowTable(model: model, rows: rows, style: .tracks, name: person.name, reveal: model.reveal, actions: RowActions(
            open: { index, _ in model.queue(.QueueReplace, rows.all.map(\.value), from: index) },
            menu: { _, indexes in NSMenu(model.trackMenu(Selection(store: rows, indexes: indexes))) },
            heart: { model.heart($0, in: rows) },
            artist: { if $0 != person.name || person.composer { model.open($0) } }), header: AnyView(header), footer: AnyView(footer))
            .rereading(model, read)
            .task { await lookUp() }
    }

    private var header: some View {
        let words = model.words
        return VStack(alignment: .leading, spacing: 12) {
            HStack(alignment: .center, spacing: LibraryViewSize.ArtistPictureButton.margin.trailing) {
                pictureButton
                VStack(alignment: .leading, spacing: 8) {
                    PageTitle(text: person.name, lines: 2)
                    if let shown {
                        Text(words.counted("Library_Tracks", shown.tracks) + " · " + words.counted("Library_Albums", shown.owns + shown.guests))
                            .foregroundStyle(look.color(.textFillColorSecondary))
                    }
                    if let credit { Text(credit).font(TextStyle.caption.font).foregroundStyle(look.color(.textFillColorSecondary)) }
                    FavoriteButton(on: favorite, name: words(person.composer ? "Marks_FavoriteComposer" : "Marks_FavoriteArtist")) {
                        favorite.toggle()
                        model.setFavorite(favorite, people: [person])
                    }
                }
                Spacer(minLength: 0)
                GoToPlayingButton(model: model).frame(maxHeight: .infinity, alignment: .top)
            }
            .fixedSize(horizontal: false, vertical: true)
            if model.settings.artistPictures == .Ask, !refused { consent }
            if !failure.isEmpty {
                InfoBar(title: words("Library_PictureError.Title"), message: failure, closeName: words("Error_LibraryClose"), kind: .failed) { failure = "" }
            }
            if let shown, shown.tracks > 0 {
                HStack(spacing: 8) {
                    Text("\(words("Search_Tracks")) · \(shown.tracks)").font(TextStyle.subtitle.font).accessibilityAddTraits(.isHeader)
                    if shown.tracks > rows.total { LinkButton(words("Home_ViewAll.Content")) { model.open(.tracks(of: person)) } }
                }
                .padding(.top, 8)
                ColumnHeader(model: model)
            }
        }
        .padding(.bottom, 4)
    }

    private var footer: some View {
        let words = model.words
        return VStack(alignment: .leading, spacing: 16) {
            if let shown {
                section(words("Search_Albums"), shown.own, shown.owns, guest: false)
                section(words("Artist_AppearsOn"), shown.guest, shown.guests, guest: true)
            }
        }
        .padding(.top, 16)
    }

    @ViewBuilder private func section(_ title: String, _ cards: [Row], _ total: Int, guest: Bool) -> some View {
        if total > 0 {
            CardRow(model: model, title: "\(title) · \(total)", cards: cards,
                    viewAll: total > cards.count ? { model.open(.albums(of: person, guest: guest)) } : nil)
        }
    }

    private var consent: some View {
        let words = model.words
        return InfoBar(title: words("Library_PictureConsent.Title"), message: words("Library_PictureConsent.Message"),
                       closeName: words("Error_LibraryClose"), kind: .told, actions: [
                           (words("Library_AllowPictures.Content"), {
                               model.change { $0.artistPictures = .Allowed }
                               Task {
                                   await model.reload()
                                   await lookUp()
                               }
                           }),
                           (words("Library_RefusePictures.Content"), { model.change { $0.artistPictures = .Refused } }),
                       ]) { refused = true }
    }

    // MARK: The picture

    private var pictureButton: some View {
        let words = model.words, rgb = Avatar.color(person.name)
        return MenuButton(style: PlainPressStyle(), entries: pictureMenu) {
            ZStack {
                Color(red: Double(rgb >> 16) / 255, green: Double(rgb >> 8 & 0xFF) / 255, blue: Double(rgb & 0xFF) / 255)
                Text(Avatar.initial(person.name)).font(.system(size: LibraryViewSize.ArtistInitial.fontSize, weight: .semibold)).foregroundStyle(.white)
                if let picture { Image(decorative: picture, scale: 1).resizable().interpolation(.high).scaledToFill() }
            }
            .frame(width: LibraryViewSize.ArtistPictureFrame.width, height: LibraryViewSize.ArtistPictureFrame.height)
            .clipShape(Circle())
        }
        .accessibilityLabel(words("Library_ArtistPictureButton.AutomationProperties.Name"))
        .help(words("Library_ArtistPictureButton.ToolTipService.ToolTip"))
    }

    private func pictureMenu() -> [MenuEntry] {
        let words = model.words, name = person.name
        var entries = [MenuEntry(title: words("Library_ChoosePicture.Text"), icon: .image) {
            let panel = NSOpenPanel()
            panel.allowedContentTypes = [.jpeg, .png, .webP]
            guard panel.runModal() == .OK, let file = panel.url?.path(percentEncoded: false) else { return }
            change(words("Library_PictureUnreadable")) { bridge, _ in bridge.setArtistPicture(std.string(name), std.string(file)) }
        }]
        guard let about else { return entries }
        if about.chosen {
            entries.append(MenuEntry(title: words("Library_RemovePicture.Text"), icon: .delete) {
                change("") { bridge, _ in bridge.removeArtistPicture(std.string(name)) }
            })
        } else if about.candidates.size() > 1 {
            entries.append(MenuEntry(title: words("Library_WhichArtist.Text"), icon: .person, children: about.candidates.map { candidate in
                let mbid = String(candidate.mbid), description = String(candidate.description)
                var title = String(candidate.name) + (description.isEmpty ? "" : " — " + description)
                if candidate.albums > 0 { title += " · " + words("Library_CandidateAlbums", String(candidate.albums)) }
                return MenuEntry(title: title, checked: candidate.mbid == about.mbid) {
                    change(words("Library_PictureLookupFailed")) { $0.chooseArtist(std.string(name), std.string(mbid), $1) }
                }
            }))
        }
        return entries
    }

    private func change(_ refusal: String, _ act: @escaping @Sendable (Bridge.ServerBridge, Server.CancellationToken) -> Bridge.PictureOutcome) {
        failure = ""
        Task {
            do { if let found = try await model.link?.read(act) { await show(found) } } catch { failure = refusal }
        }
    }

    private func lookUp() async {
        picture = model.artwork.last(.artist(person.name))
        if let found = try? await model.link?.read({ [name = person.name] in $0.artistPicture(std.string(name), true, $1) }) { await show(found) }
    }

    private func show(_ found: Server.ArtistPicture) async {
        about = found
        model.artwork.forget(.artist(person.name))
        picture = found.chosen || found.found ? await model.artwork.image(.artist(person.name)) : nil
    }

    private var credit: AttributedString? { about.flatMap { pictureCredit($0, model.words) } }

    private func read() async {
        let filter = Handed(value: person.filter)
        guard let link = model.link, let page = try? await link.read({ $0.artist(filter.value, $1) }),
              page.revision != shown?.revision
        else { return }
        let words = model.words
        var next = page.songs.map { (song: Server.LibraryTrackRow) in words.row(song) }
        var credits: [String] = []
        for row in next where !credits.contains(row.subtitle) { credits.append(row.subtitle) }
        let parts = await model.creditParts(credits)
        guard !Task.isCancelled else { return }
        for index in next.indices { next[index].credit = parts[next[index].subtitle] ?? [] }
        favorite = page.favorite
        shown = Shown(revision: page.revision, tracks: Int(page.tracks), own: page.albums.albums.map(words.row),
                      guest: page.appearances.albums.map(words.row), owns: Int(page.albums.total), guests: Int(page.appearances.total))
        if next != rows.all { rows.all = next }
    }
}

/// Who made a Wikimedia Commons picture and its license, with their pages.
func pictureCredit(_ about: Server.ArtistPicture, _ words: Words) -> AttributedString? {
    guard !about.chosen, about.found, about.source == "commons" else { return nil }
    func linked(_ text: String, _ to: String) -> AttributedString {
        var run = AttributedString(text)
        if let url = URL(string: to), url.scheme == "https" { run.link = url }
        return run
    }
    var text = AttributedString()
    if !about.author.empty() { text += AttributedString(words("Library_PictureBy", String(about.author)) + " · ") }
    if !about.license.empty() { text += linked(String(about.license), String(about.licenseUrl)) + AttributedString(" · ") }
    return text + linked("Wikimedia Commons", String(about.page))
}

/// Only dims as it is pressed.
struct PlainPressStyle: ButtonStyle {
    func makeBody(configuration: Configuration) -> some View { configuration.label.opacity(configuration.isPressed ? 0.8 : 1) }
}

// MARK: - Search

private struct SearchPage: View {
    let model: AppModel
    let query: String
    @State private var rows: RowStore?
    @State private var albums: [Row] = []
    @State private var artists: [String] = []
    @State private var totals: (tracks: Int, albums: Int, artists: Int)?
    @State private var answered = false
    @Environment(\.look) private var look

    var body: some View {
        if let rows {
            RowTable(model: model, rows: rows, style: .found, name: model.words("Search_Title", query), reveal: model.reveal, actions: RowActions(
                open: { _, row in model.queue(.QueueReplace, [row.value]) },
                menu: { _, indexes in NSMenu(model.trackMenu(Selection(store: rows, indexes: indexes))) }), header: AnyView(header(rows)))
                .rereading(model) {
                    rows.refresh()
                    await read()
                }
        } else {
            Color.clear.onAppear { rows = listing() }
        }
    }

    private func listing() -> RowStore? {
        guard let link = model.link else { return nil }
        return RowStore { [query, words = model.words] offset, limit, revision in
            RowPage(try await link.read { $0.searchTracks(std.string(query), Int64(offset), Int64(limit), .init(from: revision), $1) }, words)
        }
    }

    private func header(_ rows: RowStore) -> some View {
        let words = model.words
        func title(_ key: String, _ total: Int?) -> String { words(key) + (total.map { " · \($0)" } ?? "") }
        return VStack(alignment: .leading, spacing: 12) {
            HStack {
                VStack(alignment: .leading, spacing: 0) {
                    PageTitle(text: words("Search_Title", query), lines: 2)
                    if let totals {
                        Text([words.counted("Library_Tracks", totals.tracks), words.counted("Library_Albums", totals.albums),
                              words.counted("Search_ArtistCount", totals.artists)].joined(separator: " · "))
                            .foregroundStyle(look.color(.textFillColorSecondary))
                    }
                }
                Spacer(minLength: 12)
                GoToPlayingButton(model: model)
            }
            if answered, rows.loaded, rows.total == 0, albums.isEmpty, artists.isEmpty {
                Text(words("Search_None")).foregroundStyle(look.color(.textFillColorSecondary))
            }
            if !albums.isEmpty {
                CardRow(model: model, title: title("Search_Albums", totals?.albums), cards: albums)
            }
            if !artists.isEmpty { people(title("Search_Artists", totals?.artists)) }
            if rows.total > 0 {
                Text(title("Search_Tracks", totals?.tracks)).font(TextStyle.subtitle.font).accessibilityAddTraits(.isHeader)
                ColumnHeader(model: model, style: .found, marks: false)
            }
        }
        .padding(.bottom, 4)
    }

    private func people(_ title: String) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(title).font(TextStyle.subtitle.font).accessibilityAddTraits(.isHeader)
            ScrollView(.horizontal) {
                HStack(spacing: 8) {
                    ForEach(artists, id: \.self) { name in
                        Button { model.open(name) } label: {
                            IconLabel(icon: .person, text: name).padding(.horizontal, 12).padding(.vertical, 6)
                                .background(look.color(.controlFillColorDefault), in: RoundedRectangle(cornerRadius: 16))
                                .overlay { RoundedRectangle(cornerRadius: 16).strokeBorder(look.color(.controlStrokeColorDefault)) }
                        }
                        .buttonStyle(PlainPressStyle())
                        .overlay(ContextMenuArea { NSMenu(model.personMenu(Row(value: name, title: name), RowStore([Row(value: name)]), [0])) })
                    }
                }
            }
            .scrollIndicators(.automatic)
        }
    }

    private func read() async {
        guard let link = model.link else { return }
        guard let found = try? await link.read({ [query] in $0.searchLibrary(std.string(query), 0, 50, .init(from: nil), false, $1) }) else { return }
        let words = model.words
        let cards = found.albums.map { (album: Server.LibraryAlbumResult) in words.row(album) }
        let names = found.artists.map { String($0) }
        if cards != albums { albums = cards }
        if names != artists { artists = names }
        answered = true
        guard let counted = try? await link.read({ [query] in $0.searchLibrary(std.string(query), 0, 1, .init(from: nil), true, $1) }) else { return }
        totals = (Int(counted.tracks.total), Int(counted.totalAlbums), Int(counted.totalArtists))
    }
}

/// Gives what it lies over a context menu, every other click passing through.
private struct ContextMenuArea: NSViewRepresentable {
    let menu: () -> NSMenu

    func makeNSView(context: Context) -> Area { Area() }
    func updateNSView(_ view: Area, context: Context) { view.make = menu }

    final class Area: NSView {
        var make: (() -> NSMenu)?

        override func hitTest(_ point: NSPoint) -> NSView? {
            let event = NSApp.currentEvent
            let asked = event?.type == .rightMouseDown || event?.type == .leftMouseDown && event?.modifierFlags.contains(.control) == true
            return asked ? super.hitTest(point) : nil
        }

        override func menu(for _: NSEvent) -> NSMenu? { make?() }
    }
}
