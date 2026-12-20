// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import SwiftUI

/// One folder at a time, or every library folder as one tree (Settings › Interface).
struct FoldersPage: View {
    let model: AppModel
    let folder: Int64?

    var body: some View {
        if model.settings.folderTree { TreePage(model: model) } else { FolderPage(model: model, folder: folder) }
    }
}

// MARK: - One folder

private struct FolderPage: View {
    let model: AppModel
    let folder: Int64?
    @State private var shown: Shown?
    @State private var rows = RowStore()
    @Environment(\.look) private var look

    private struct Shown: Equatable {
        struct Step: Equatable { let id: Int64, name: String }

        let revision: UInt64
        let trail: [Step]
        let folders, tracks: [Row]
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(alignment: .center, spacing: 8) {
                VStack(alignment: .leading, spacing: 0) {
                    PageTitle(text: title, lines: 2)
                    if let shown, !shown.trail.isEmpty { trail(shown.trail).padding(.top, 4) }
                    if let folder { actions(folder).padding(.top, 12) }
                }
                Spacer(minLength: 12)
                IconButton(icon: grid ? .textBulletListLtr : .grid, name: model.words(grid ? "Library_ShowList" : "Library_ShowGrid")) {
                    model.change { $0.folderGrid.toggle() }
                }
                GoToPlayingButton(model: model)
            }
            if let shown {
                if shown.folders.isEmpty, shown.tracks.isEmpty, model.roots.isEmpty {
                    Text(model.words("Library_Empty.Text")).foregroundStyle(look.color(.textFillColorSecondary))
                }
                list(shown)
            }
        }
        .rereading(model, read)
        .onChange(of: grid) { fill() }
        .onChange(of: model.sought) { seek() }
    }

    private var grid: Bool { model.settings.folderGrid }
    private var title: String { folder == nil ? model.words(PageTag.folders.title) : shown?.trail.last?.name ?? " " }

    @ViewBuilder private func list(_ shown: Shown) -> some View {
        let tiles = grid && !shown.folders.isEmpty
        if tiles, shown.tracks.isEmpty {
            CoverWall(model: model, rows: rows, round: false, name: title, open: open) { row, indexes in
                NSMenu(model.folderMenu(row, Selection(store: rows, indexes: indexes)))
            }
            .padding(.leading, -CardView.padding)
        } else {
            // ponytail: the tiles over a folder's own tracks are all made at once; few folders hold both.
            RowTable(model: model, rows: rows, style: .folders, name: title, reveal: model.reveal, actions: RowActions(
                open: { index, row in
                    if row.folder { open(row) } else { model.playFolder(shown.tracks, from: index - (tiles ? 0 : shown.folders.count)) }
                },
                menu: { row, indexes in NSMenu(model.folderMenu(row, Selection(store: rows, indexes: indexes))) }),
                header: tiles ? AnyView(CardGrid(model: model, cards: shown.folders, open: open) { row in
                    NSMenu(model.folderMenu(row, Selection(store: RowStore([row]), indexes: [0])))
                }.padding(.bottom, 12)) : nil)
                .id(tiles)
                // Once the list is there to be scrolled.
                .task(id: shown.revision) { seek() }
        }
    }

    private func open(_ row: Row) { model.open(.folder(row.id)) }

    private func trail(_ steps: [Shown.Step]) -> some View {
        let root = model.words(PageTag.folders.title), names = [root] + steps.map(\.name)
        return HStack(spacing: 2) {
            ForEach(Array(names.enumerated()), id: \.offset) { index, name in
                if index > 0 { Icon.chevronRight.text(size: 10).foregroundStyle(look.color(.textFillColorSecondary)).accessibilityHidden(true) }
                if index == steps.count {
                    Text(name).lineLimit(1).layoutPriority(1)
                } else {
                    Button { model.open(index == 0 ? .tag(.folders) : .folder(steps[index - 1].id)) } label: {
                        Text(name).lineLimit(1).foregroundStyle(look.color(.textFillColorSecondary)).padding(.horizontal, 4).frame(height: 24)
                    }
                    .buttonStyle(SubtleButtonStyle())
                }
            }
        }
        .padding(.leading, -4)
        .accessibilityElement(children: .contain)
        .accessibilityLabel(model.words("Library_FolderPath", names.joined(separator: " › ")))
    }

    private func actions(_ folder: Int64) -> some View {
        let words = model.words
        let whole = Selection(store: RowStore([Row(id: folder, folder: true)]), indexes: [0])
        return HStack(spacing: 1) {
            Button { model.play(folder: folder) } label: { IconLabel(icon: .play, text: words("Library_PlayButton.Text")) }
                .buttonStyle(FilledButtonStyle())
                .accessibilityLabel(words("Library_PlayFolder.AutomationProperties.Name"))
                .help(words("Library_PlayFolder.ToolTipService.ToolTip"))
            MenuButton(style: FilledButtonStyle()) {
                [MenuEntry(title: words("Library_PlayFolderNext.Text"), icon: .next) { model.queue(.QueuePlayNext, whole) },
                 MenuEntry(title: words("Library_QueueFolder.Text"), icon: .add) { model.queue(.QueueAdd, whole) }]
            } label: { Icon.chevronDown.text(size: 10) }
                .accessibilityLabel(words("Mac_MoreActions")).help(words("Mac_MoreActions"))
        }
    }

    private func read() async {
        guard let found = await model.browse(folder), found.revision != shown?.revision, !Task.isCancelled else { return }
        shown = Shown(revision: found.revision, trail: found.trail.map { .init(id: $0.id, name: String($0.name)) },
                      folders: found.folders.map(model.words.row), tracks: model.words.folderRows(Array(found.tracks)))
        fill()
    }

    private func fill() {
        guard let shown else { return }
        let next = (grid && !shown.folders.isEmpty && !shown.tracks.isEmpty ? [] : shown.folders) + shown.tracks
        if next != rows.all { rows.all = next }
    }

    private func seek() {
        guard model.sought != 0, let index = rows.all.firstIndex(where: { $0.file == model.sought }) else { return }
        model.sought = 0
        model.show(index, select: true)
    }
}

// MARK: - The tree

private struct TreePage: View {
    let model: AppModel
    @State private var tree = FolderTree()
    @Environment(\.look) private var look

    var body: some View {
        let name = model.words(PageTag.folders.title)
        VStack(alignment: .leading, spacing: 12) {
            HStack(spacing: 8) {
                PageTitle(text: name)
                Spacer(minLength: 12)
                GoToPlayingButton(model: model)
            }
            if tree.rows.total == 0, model.roots.isEmpty {
                Text(model.words("Library_Empty.Text")).foregroundStyle(look.color(.textFillColorSecondary))
            }
            RowTable(model: model, rows: tree.rows, style: .tree, name: name, reveal: model.reveal, actions: RowActions(
                open: { index, row in if row.folder { tree.toggle(index, model) } },
                play: { index, row in
                    if row.folder { model.play(folder: row.id) } else if let (tracks, place) = tree.siblings(index) {
                        model.playFolder(tracks, from: place)
                    }
                },
                fold: { index, open in tree.fold(index, open: open, model) },
                menu: { row, indexes in NSMenu(model.folderMenu(row, Selection(store: tree.rows, indexes: indexes))) }))
        }
        .rereading(model) {
            await tree.read(model)
            await seek()
        }
        .onChange(of: model.sought) { Task { await seek() } }
    }

    private func seek() async {
        let file = model.sought
        guard file != 0 else { return }
        await tree.open(model.playing.folders, model)
        guard model.sought == file, let index = tree.rows.all.firstIndex(where: { $0.file == file }) else { return }
        model.sought = 0
        model.show(index, select: true)
    }
}

/// The library folders, the folders opened below them and their tracks, line by line.
@MainActor
final class FolderTree {
    let rows = RowStore()
    private var revision: UInt64?
    /// Those opened, also inside a closed one; kept in the data folder, so the tree opens as it was left.
    private var opened: Set<Int64>
    private let file: URL

    init(data: String = String(Bridge.dataFolder())) {
        file = URL(filePath: data).appending(path: "folder-tree-open")
        let kept = (try? String(contentsOf: file, encoding: .utf8)) ?? ""
        opened = Set(kept.split(separator: "\n").compactMap { Int64($0) })
    }

    private func save() {
        try? opened.sorted().map { "\($0)\n" }.joined().write(to: file, atomically: true, encoding: .utf8)
    }

    /// Reads the whole tree again when the library changed.
    func read(_ model: AppModel) async {
        while let root = await model.browse(nil), root.revision != revision, !Task.isCancelled {
            let before = opened
            let lines = await lines(root, depth: 0, model)
            // Opened or closed while it was read.
            guard before == opened else { continue }
            revision = root.revision
            rows.all = lines
        }
    }

    func open(_ folders: [Int64], _ model: AppModel) async {
        guard !opened.isSuperset(of: folders) else { return }
        opened.formUnion(folders)
        save()
        revision = nil
        await read(model)
    }

    private func lines(_ listing: Server.LibraryFolderListing, depth: Int, _ model: AppModel) async -> [Row] {
        var lines: [Row] = []
        for folder in listing.folders {
            var row = model.words.row(folder)
            (row.subtitle, row.detail, row.depth) = ("", "(\(folder.tracks))", depth)
            row.expanded = opened.contains(row.id)
            lines.append(row)
            if row.expanded, let below = await model.browse(row.id) { lines += await self.lines(below, depth: depth + 1, model) }
        }
        return lines + listing.tracks.map { track in
            var row = model.words.row(track)
            if !track.name.empty() { row.title = String(track.name) }
            (row.subtitle, row.detail, row.trailing, row.marks, row.depth) = ("", "", "", false, depth)
            return row
        }
    }

    func toggle(_ index: Int, _ model: AppModel) {
        guard var row = rows[index], row.folder else { return }
        row.expanded.toggle()
        rows.splice(index..<index + 1, [row])
        if row.expanded {
            opened.insert(row.id)
            Task {
                guard let found = await model.browse(row.id) else { return }
                let below = await lines(found, depth: row.depth + 1, model)
                // Closed again, or read by another, while this was.
                guard let at = rows.all.firstIndex(where: { $0.folder && $0.id == row.id }), rows.all[at].expanded,
                      Self.below(at, in: rows.all).isEmpty
                else { return }
                rows.splice(at + 1..<at + 1, below)
            }
        } else {
            opened.remove(row.id)
            rows.splice(Self.below(index, in: rows.all), [])
        }
        save()
    }

    /// The lines of what the folder at `index` holds.
    nonisolated static func below(_ index: Int, in rows: [Row]) -> Range<Int> {
        let end = rows[(index + 1)...].firstIndex { $0.depth <= rows[index].depth } ?? rows.count
        return index + 1..<end
    }

    nonisolated static func parent(_ index: Int, in rows: [Row]) -> Int? { rows[..<index].lastIndex { $0.depth < rows[index].depth } }

    /// What → and ← do: they open and close a folder, and ← goes from a closed one or a track to the folder it is in.
    /// Gives the line to go to; none when the key did nothing.
    func fold(_ index: Int, open: Bool, _ model: AppModel) -> Int? {
        guard let row = rows[index] else { return nil }
        if row.folder, row.expanded != open {
            toggle(index, model)
            return index
        }
        return open ? nil : Self.parent(index, in: rows.all)
    }

    /// The tracks of the folder the track at `index` is in, and its place among them.
    func siblings(_ index: Int) -> ([Row], Int)? {
        let all = rows.all
        guard let parent = Self.parent(index, in: all) else { return nil }
        let tracks = Self.below(parent, in: all).filter { !all[$0].folder && all[$0].depth == all[index].depth }
        return tracks.firstIndex(of: index).map { (tracks.map { all[$0] }, $0) }
    }
}

// MARK: - What it does

extension AppModel {
    /// Without `folder`, the library folders.
    func browse(_ folder: Int64?) async -> Server.LibraryFolderListing? {
        try? await link?.read { $0.browseFolder(.init(from: folder), $1) }
    }

    /// Plays the tracks of a folder from one on and, as Settings › Playback has it, on to the end of its library folder.
    func playFolder(_ tracks: [Row], from index: Int) {
        guard tracks.indices.contains(index) else { return }
        guard settings.folderPlaysOn, let link else { return queue(.QueueReplace, tracks.map(\.value), from: index) }
        // The folder plays at once; a library folder of tens of thousands of tracks takes seconds to read, so they follow.
        let own = Array(tracks[index...])
        queue(.QueueReplace, own.map(\.value))
        folderPlay += 1
        let play = folderPlay
        Task {
            let first = own[0].id
            guard let found = try? await link.read({ $0.folderTracksFrom(first, $1) }), found.count > own.count,
                  zip(found, own).allSatisfy({ $0.id == $1.id })
            else { return }
            let rest = found[own.count...].map { String($0.path) }
            // Only onto the queue this made, once the Server holds it: a sleeping NAS may take 15 s to open the track.
            let files = Bridge.Ids(own.map(\.file))
            for _ in 0..<150 {
                guard play == folderPlay else { return }
                if Bridge.holds(link.now.queue.entries, files) { return queue(.QueueAdd, rest) }
                try? await Task.sleep(for: .milliseconds(100))
            }
        }
    }

    func play(folder: Int64) {
        Task { playFolder(await tracks(below: folder), from: 0) }
    }

    /// Every track in a folder and below it, as far as playing them needs.
    func tracks(below folder: Int64) async -> [Row] {
        let found = try? await link?.read { $0.folderTracks(folder, $1) }
        return (found ?? []).map { Row(id: $0.id, value: String($0.path), file: $0.track.file) }
    }

    func folderMenu(_ row: Row, _ selection: Selection) -> [MenuEntry] {
        guard row.folder else { return trackMenu(row, selection) }
        return [MenuEntry(title: words("Library_MenuPlayNow"), icon: .play) { self.play(folder: row.id) }]
            + queueEntries(selection) + [.separator] + playlistEntries(selection, \.trackSource) + [.separator]
            + [MenuEntry(title: words("Library_MenuScanFolder"), icon: .arrowSync) { Task { await self.scan(row.id) } }.shown {
                let scan = try? await self.link?.read { bridge, _ in bridge.scanProgress() }
                return scan?.scans == 0
            }]
    }

    /// Scans a folder, or without one all, and says so when what it is on is offline.
    func scan(_ folder: Int64? = nil) async {
        guard let started = try? await link?.read({ bridge, _ in bridge.scanNow(.init(from: folder)) }), started == .Offline else { return }
        await Dialog.tell(words("Library_ScanOfflineTitle"), words(folder == nil ? "Library_ScanAllOffline" : "Library_ScanFolderOffline"),
                          close: words("Library_ScanOfflineClose"))
    }
}

extension Words {
    func row(_ folder: Server.LibraryFolderEntry) -> Row {
        Row(id: folder.id, title: String(folder.name), subtitle: String(folder.location), folder: true)
    }

    /// A folder's tracks with their places on their albums, of several discs with the disc's too, and their file names.
    func folderRows(_ tracks: [Server.LibraryTrackRow]) -> [Row] {
        let discs = tracks.contains { $0.disc > 1 }
        return tracks.map { track in
            var row = row(track)
            row.marks = false
            if track.number > 0 { row.number = (discs && track.disc > 0 ? "\(track.disc)-" : "") + "\(track.number)" }
            row.fileName = track.name.empty() ? URL(filePath: row.value).lastPathComponent : String(track.name)
            return row
        }
    }
}
