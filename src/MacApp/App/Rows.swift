// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import Foundation
import Observation

struct CreditPart: Equatable, Sendable {
    let text: String
    let opens: Bool
}

struct Row: Equatable, Sendable {
    var id: Int64 = 0
    var value = ""
    var title = "", subtitle = "", detail = "", trailing = ""
    var number = ""
    var file: Int64 = 0
    var durationMs: Int64 = 0
    var marks = false
    var favorite = false
    var unavailable = false
    var composer = false
    var current = false
    var automatic = false
    var credit: [CreditPart] = []
    var folder = false
    var fileName = ""
    var depth = 0
    var expanded = false
    var month = false
    var covers: [Int64] = []
}

struct Playing: Equatable {
    var file: Int64 = 0
    var album: Int64 = 0
    var paused = false
    var albumTitle = ""
    var folders: [Int64] = []
}

func clock(_ ms: Int64) -> String {
    let seconds = ms / 1000
    let minutes = String(format: "%02lld:%02lld", seconds / 60 % 60, seconds % 60)
    return seconds < 3600 ? String(minutes.hasPrefix("0") ? minutes.dropFirst() : minutes[...]) : "\(seconds / 3600):\(minutes)"
}

enum Avatar {
    static func initial(_ name: String) -> String { name.first { $0.isLetter || $0.isNumber }?.uppercased() ?? "" }

    static func color(_ name: String) -> UInt32 {
        let colors: [UInt32] = [0x6B5B95, 0x3F7A8C, 0x8C6A4A, 0x557A46, 0x8C4A5E, 0x4A5E8C, 0x7A6A2E, 0x5E5E6E]
        let hash = name.utf16.reduce(2_166_136_261 as UInt32) { ($0 ^ UInt32($1)) &* 16_777_619 }
        return colors[Int(hash % 8)]
    }
}

extension Words {
    private func orUnknown(_ text: std.string) -> String {
        let name = String(text).trimmingCharacters(in: .whitespacesAndNewlines)
        return name.isEmpty ? self("Library_Unknown") : name
    }

    private func title(_ title: std.string, file: std.string) -> String {
        let name = String(title).trimmingCharacters(in: .whitespacesAndNewlines)
        return name.isEmpty && !file.empty() ? fileTitle(String(file)) : orUnknown(title)
    }

    func row(_ t: Server.LibraryTrackRow) -> Row {
        Row(id: t.id, value: String(t.path), title: title(t.title, file: t.name.empty() ? t.path : t.name), subtitle: String(t.artist),
            detail: String(t.album), trailing: clock(t.durationMs), file: t.track.file, durationMs: t.durationMs, marks: true,
            favorite: t.favorite)
    }

    func row(_ t: Server.LibraryTrack) -> Row {
        Row(id: t.id, value: String(t.path), title: title(t.title, file: t.path), subtitle: String(t.artist),
            detail: String(t.album), trailing: t.durationMs > 0 ? clock(t.durationMs) : "", file: t.file, durationMs: t.durationMs)
    }

    func row(_ a: Server.LibraryAlbum) -> Row {
        Row(id: a.id, title: orUnknown(a.title), subtitle: String(a.artist), trailing: counted("Library_Tracks", Int(a.tracks)),
            favorite: a.favorite)
    }

    func row(_ a: Server.LibraryAlbumResult) -> Row { Row(id: a.id, title: orUnknown(a.title), subtitle: String(a.artist)) }

    func row(_ g: Server.LibraryGroup) -> Row {
        Row(value: String(g.name), title: orUnknown(g.name), subtitle: g.albums > 0 ? counted("Library_Albums", Int(g.albums)) : "",
            trailing: counted("Library_Tracks", Int(g.tracks)), favorite: g.favorite, composer: g.field == .Composer)
    }

    func row(_ m: Server.PlayedMonth) -> Row {
        let start = String(m.start)
        return Row(value: start, title: month(start), subtitle: counted("Library_Tracks", Int(m.tracks)), month: true, covers: Array(m.covers))
    }

    func month(_ start: String) -> String {
        guard let date = try? Date(start, strategy: .iso8601.year().month().day()) else { return start }
        return date.formatted(Date.FormatStyle(locale: locale, calendar: Calendar(identifier: .gregorian), timeZone: .gmt).year().month(.wide))
    }

    func favoriteRow(_ g: Server.LibraryGroup) -> Row {
        var row = row(g)
        row.detail = self(row.composer ? "Library_RoleComposer" : "Library_RoleArtist")
        return row
    }

    func row(_ p: Server.PlaylistSummary) -> Row {
        Row(id: p.id, title: String(p.name), trailing: counted("Library_Tracks", Int(p.tracks)))
    }

    func row(_ i: Server.PlaylistItem) -> Row {
        let file = i.track.value?.file ?? 0
        return Row(id: i.id, value: String(i.path), title: title(i.title, file: i.name.empty() ? i.path : i.name),
                   subtitle: String(i.artist), detail: String(i.album), trailing: i.durationMs > 0 ? clock(i.durationMs) : "",
                   file: file, durationMs: i.durationMs, marks: file != 0, favorite: i.favorite, unavailable: !i.available)
    }

    func albumRows(_ album: Server.LibraryAlbumDetail, credits: [String: [CreditPart]]) -> [Row] {
        let tracks = Array(album.tracks)
        let oneArtist = tracks.allSatisfy { $0.artist == tracks[0].artist }
        return tracks.map { track in
            var row = row(track)
            row.detail = ""
            if oneArtist { row.subtitle = "" } else { row.credit = credits[row.subtitle] ?? [] }
            if track.number > 0 { row.number = (album.album.discs > 1 ? "\(track.disc)-" : "") + "\(track.number)." }
            return row
        }
    }
}

extension RowPage<Row> {
    init(_ page: Server.LibraryTrackRowPage, _ words: Words) {
        self.init(revision: page.revision, total: Int(page.total), rows: page.tracks.map(words.row))
    }
    init(_ page: Server.LibraryTrackPage, _ words: Words) {
        self.init(revision: page.revision, total: Int(page.total), rows: page.tracks.map(words.row))
    }
    init(_ page: Server.LibraryAlbumPage, _ words: Words) {
        self.init(revision: page.revision, total: Int(page.total), rows: page.albums.map(words.row))
    }
    init(_ page: Server.LibraryGroupPage, _ words: Words) {
        self.init(revision: page.revision, total: Int(page.total), rows: page.groups.map(words.row))
    }
}

@MainActor
@Observable
final class RowStore {
    private(set) var total = 0
    private(set) var loaded = false
    @ObservationIgnored var arrived: ((Range<Int>?) -> Void)?
    @ObservationIgnored var spliced: ((Range<Int>, Int) -> Void)?
    @ObservationIgnored private var fixed: [Row] = []
    @ObservationIgnored private var make: ((Int) -> Row)?
    @ObservationIgnored private let paged: PagedRows<Row>?
    @ObservationIgnored private let fetch: PagedRows<Row>.Fetch?
    @ObservationIgnored private var hearts: [Int64: Bool] = [:]

    init(_ rows: [Row] = []) {
        (paged, fetch) = (nil, nil)
        (fixed, total, loaded) = (rows, rows.count, true)
    }

    init(fetch: @escaping PagedRows<Row>.Fetch) {
        self.fetch = fetch
        let paged = PagedRows(fetch: fetch)
        self.paged = paged
        paged.arrived = { [weak self, unowned paged] range in
            guard let self else { return }
            if range == nil {
                hearts = [:]
                if total != paged.total { total = paged.total }
                if !loaded { loaded = true }
            }
            arrived?(range)
        }
    }

    subscript(index: Int) -> Row? {
        marked(paged?[index] ?? (index < total ? make?(index) : nil) ?? (fixed.indices.contains(index) ? fixed[index] : nil))
    }

    func held(_ indexes: IndexSet) -> [Row]? {
        var rows: [Row] = []
        for index in indexes {
            guard let row = paged == nil ? self[index] : marked(paged?.held(index)) else { return nil }
            rows.append(row)
        }
        return rows
    }

    private func marked(_ row: Row?) -> Row? {
        guard var row else { return nil }
        if let heart = hearts[row.file], row.file != 0 { row.favorite = heart }
        return row
    }

    var all: [Row] {
        get { fixed }
        set {
            (fixed, total) = (newValue, newValue.count)
            arrived?(nil)
        }
    }

    func splice(_ range: Range<Int>, _ rows: [Row]) {
        fixed.replaceSubrange(range, with: rows)
        total = fixed.count
        spliced?(range, rows.count)
    }

    func show(_ total: Int, same: Bool = false, _ make: @escaping (Int) -> Row) {
        self.make = make
        hearts = [:]
        if self.total != total { self.total = total }
        arrived?(same ? 0..<total : nil)
    }

    func refresh() { paged?.refresh() }

    func mark(_ files: some Sequence<Int64>, favorite: Bool) {
        let files = Set(files)
        if paged == nil, make == nil {
            for index in fixed.indices where files.contains(fixed[index].file) { fixed[index].favorite = favorite }
        } else {
            for file in files { hearts[file] = favorite }
        }
        arrived?(0..<total)
    }

    var revision: UInt64? { paged?.revision }

    func rows(at indexes: IndexSet, _ revision: UInt64?) async throws -> [Row] {
        guard let fetch, let revision else { return indexes.compactMap { self[$0] } }
        var rows: [Row] = []
        for range in indexes.rangeView {
            for offset in stride(from: range.lowerBound, to: range.upperBound, by: 500) {
                rows += try await fetch(offset, min(500, range.upperBound - offset), revision).rows
            }
        }
        return rows
    }
}
