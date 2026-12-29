// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import SwiftUI

struct FoldersPage: View {
    let model: AppModel
    let folder: Int64?

    var body: some View {
        if model.settings.folderTree { TreePage(model: model) } else { FolderPage(model: model, folder: folder) }
    }
}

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
            RowTable(model: model, rows: rows, style: .folders, name: title, reveal: model.reveal, actions: RowActions(
                open: { index, row in
                    if row.folder { open(row) } else { model.playFolder(shown.tracks, from: index - (tiles ? 0 : shown.folders.count)) }
                },
                menu: { row, indexes in NSMenu(model.folderMenu(row, Selection(store: rows, indexes: indexes))) }),
                header: tiles ? AnyView(CardGrid(model: model, cards: shown.folders, open: open) { row in
                    NSMenu(model.folderMenu(row, Selection(store: RowStore([row]), indexes: [0])))
                }.padding(.bottom, 12)) : nil)
                .id(tiles)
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

@MainActor
final class FolderTree {
    let rows = RowStore()
    private var revision: UInt64?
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

    func read(_ model: AppModel) async {
        while let root = await model.browse(nil), root.revision != revision, !Task.isCancelled {
            let before = opened
            let lines = await lines(root, depth: 0, model)
            guard before == opened else { continue }
            guard let lines, !Task.isCancelled else { return }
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

    private func lines(_ listing: Server.LibraryFolderListing, depth: Int, _ model: AppModel) async -> [Row]? {
        var lines: [Row] = []
        for folder in listing.folders {
            var row = model.words.row(folder)
            (row.subtitle, row.detail, row.depth) = ("", "(\(folder.tracks))", depth)
            row.expanded = opened.contains(row.id)
            lines.append(row)
            guard row.expanded else { continue }
            guard let found = await model.browse(row.id), let below = await self.lines(found, depth: depth + 1, model) else { return nil }
            lines += below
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
                guard let found = await model.browse(row.id), let below = await lines(found, depth: row.depth + 1, model) else {
                    return revision = nil
                }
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

    nonisolated static func below(_ index: Int, in rows: [Row]) -> Range<Int> {
        let end = rows[(index + 1)...].firstIndex { $0.depth <= rows[index].depth } ?? rows.count
        return index + 1..<end
    }

    nonisolated static func parent(_ index: Int, in rows: [Row]) -> Int? { rows[..<index].lastIndex { $0.depth < rows[index].depth } }

    func fold(_ index: Int, open: Bool, _ model: AppModel) -> Int? {
        guard let row = rows[index] else { return nil }
        if row.folder, row.expanded != open {
            toggle(index, model)
            return index
        }
        return open ? nil : Self.parent(index, in: rows.all)
    }

    func siblings(_ index: Int) -> ([Row], Int)? {
        let all = rows.all
        guard let parent = Self.parent(index, in: all) else { return nil }
        let tracks = Self.below(parent, in: all).filter { !all[$0].folder && all[$0].depth == all[index].depth }
        return tracks.firstIndex(of: index).map { (tracks.map { all[$0] }, $0) }
    }
}

extension AppModel {
    func browse(_ folder: Int64?) async -> Server.LibraryFolderListing? {
        try? await link?.read { $0.browseFolder(.init(from: folder), $1) }
    }

    func playFolder(_ tracks: [Row], from index: Int) {
        guard tracks.indices.contains(index) else { return }
        guard settings.folderPlaysOn, let link else { return queue(.QueueReplace, tracks.map(\.value), from: index) }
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
