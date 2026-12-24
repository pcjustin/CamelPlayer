// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import SwiftUI

/// What of the library can be put right: missing covers, tags and numbers, files that do not read, and tracks held twice.
struct HealthPage: View {
    let model: AppModel
    @State private var health: Handed<Server.LibraryHealth>?
    @Environment(\.look) private var look

    private struct Line {
        let title: String
        var detail = ""
        var act: (() -> Void)?
    }

    /// Told apart from the rows of the other sections too, which the page lays out as one list.
    private struct Numbered<Value>: Identifiable {
        let id: String
        let value: Value
    }

    private func numbered<Value>(_ key: String, _ values: [Value]) -> [Numbered<Value>] {
        values.enumerated().map { Numbered(id: "\(key) \($0)", value: $1) }
    }

    var body: some View {
        let words = model.words
        VStack(alignment: .leading, spacing: 12) {
            VStack(alignment: .leading, spacing: 0) {
                PageTitle(text: words(PageTag.health.title))
                if total > 0 { Text(words.counted("Health_Items", total)).foregroundStyle(look.color(.textFillColorSecondary)) }
            }
            if let health = health?.value {
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 4) {
                        section("Health_NoCover", health.noCoverCount, health.noCover.map { album($0, String($0.folder)) })
                        section("Health_Untagged", health.untaggedCount, health.untagged.map(untagged))
                        section("Health_Numbering", health.numberingCount, health.numbering.map(numbering))
                        section("Health_Unreadable", health.unreadableCount, health.unreadable.map(unreadable))
                        if !health.duplicates.empty() {
                            header("Health_Duplicates", health.duplicatesCount)
                            ForEach(numbered("Health_Duplicates", Array(health.duplicates))) { duplicates($0.value) }
                        }
                        if total == 0 { Text(words("Health_Nothing")).foregroundStyle(look.color(.textFillColorSecondary)) }
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(EdgeInsets(top: 0, leading: 0, bottom: 16, trailing: 20))
                }
            } else if !model.serves("libraryHealth") { Text(words("Health_OlderServer")) } else { ProgressView().accessibilityLabel(words("Library_Loading.AutomationProperties.Name")) }
        }
        .rereading(model, read)
    }

    private var total: Int {
        health.map { Int($0.value.noCoverCount + $0.value.untaggedCount + $0.value.numberingCount + $0.value.unreadableCount + $0.value.duplicatesCount) } ?? 0
    }

    private func read() async {
        guard let link = model.link, model.serves("libraryHealth") else { return }
        if let health, let now = try? await link.read({ $0.albums(.Added, false, .init(), 0, 1, .init(from: nil), $1) }).revision,
           now == health.value.revision { return }
        if let found = try? await link.read({ $0.libraryHealth($1) }) { health = Handed(value: found) }
    }

    private func change(_ change: @escaping @Sendable (Bridge.ServerBridge) -> Bridge.DoneOutcome) {
        Task {
            do { _ = try await model.link?.read { bridge, _ in change(bridge) } } catch { NSLog("CamelPlayer: duplicates: \(error)") }
            await read()
        }
    }

    // MARK: The lines

    private func album(_ found: Server.LibraryAlbumInFolder, _ detail: String) -> Line {
        let id = found.album.id, title = String(found.album.title)
        return Line(title: "\(title) — \(String(found.album.artist))", detail: detail) { model.open(.album(id, title: title)) }
    }

    private func untagged(_ found: Server.LibraryUntagged) -> Line {
        let words = model.words, path = String(found.track.path), id = found.album, title = String(found.track.album)
        let lacks = [(found.title, "Health_Title"), (found.artist, "Health_Artist"), (found.albumName, "Health_Album")]
            .filter(\.0).map { words($0.1) }.joined(separator: words("Health_Separator"))
        return Line(title: found.track.title.empty() ? fileName(path) : String(found.track.title),
                    detail: words("Health_Lacks", lacks) + " · " + path, act: id == 0 ? nil : { model.open(.album(id, title: title)) })
    }

    private func numbering(_ found: Server.LibraryNumbering) -> Line {
        let words = model.words
        let parts = [found.missing.empty() ? "" : words("Health_Missing", Self.numbers(found.missing.map { ($0.disc, $0.number) })),
                     found.repeated.empty() ? "" : words("Health_Repeated", Self.numbers(found.repeated.map { ($0.disc, $0.number) })),
                     String(found.album.folder)]
        return album(found.album, parts.filter { !$0.isEmpty }.joined(separator: " · "))
    }

    /// "3, 7", or "1-3, 2-7" where a disc other than the first has some.
    nonisolated static func numbers(_ gaps: [(disc: Int64, number: Int64)]) -> String {
        let discs = gaps.contains { $0.disc > 1 }
        return gaps.map { (discs ? "\($0.disc)-" : "") + "\($0.number)" }.joined(separator: ", ")
    }

    private func unreadable(_ found: Server.LibraryUnreadable) -> Line {
        let path = String(found.path)
        let show = { NSWorkspace.shared.activateFileViewerSelecting([URL(filePath: path)]) }
        return Line(title: path, detail: model.words(found.damaged.value?.key ?? "Health_ScanUnread"), act: model.elsewhere ? nil : show)
    }

    private func header(_ key: String, _ count: Int64) -> some View {
        Text(model.words(key) + " · \(count)").font(TextStyle.bodyStrong.font).accessibilityAddTraits(.isHeader).padding(.top, 12)
    }

    @ViewBuilder private func section(_ key: String, _ count: Int64, _ lines: [Line]) -> some View {
        if count > 0 {
            header(key, count)
            if lines.count < count {
                Text(model.words("Health_Shown", String(lines.count), String(count))).foregroundStyle(look.color(.textFillColorSecondary))
            }
            ForEach(numbered(key, lines)) { row in
                let line = row.value
                Button { line.act?() } label: {
                    VStack(alignment: .leading, spacing: 0) {
                        Text(line.title).lineLimit(1).tooltip(line.title)
                        if !line.detail.isEmpty {
                            Text(line.detail).lineLimit(1).tooltip(line.detail).foregroundStyle(look.color(.textFillColorSecondary))
                        }
                    }
                    .frame(maxWidth: .infinity, alignment: .leading).padding(.horizontal, 16).padding(.vertical, 4)
                }
                .buttonStyle(SubtleButtonStyle())
            }
        }
    }

    // MARK: Tracks held twice

    private func duplicates(_ group: Server.LibraryDuplicateGroup) -> some View {
        let words = model.words, copies = Array(group.copies), ids = copies.map(\.track.id), settled = copies.contains(where: \.hidden)
        return VStack(alignment: .leading, spacing: 4) {
            if let first = copies.first?.track { Text("\(String(first.title)) — \(String(first.artist))") }
            Text(words(group.identical ? "Health_Identical" : "Health_Likely")).foregroundStyle(look.color(.textFillColorSecondary))
            ForEach(copies, id: \.track.id) { copy in
                let path = String(copy.track.path), id = copy.track.id
                HStack(spacing: 12) {
                    VStack(alignment: .leading, spacing: 0) {
                        Text(what(copy))
                        Text(path).lineLimit(1).tooltip(path).foregroundStyle(look.color(.textFillColorSecondary))
                    }
                    .frame(maxWidth: .infinity, alignment: .leading).accessibilityElement(children: .combine)
                    if !settled {
                        Button(words("Health_KeepOnly")) { change { $0.hideDuplicates(id, Bridge.Ids(ids)) } }
                            .buttonStyle(FilledButtonStyle()).accessibilityLabel("\(words("Health_KeepOnly")), \(path)")
                    } else if copy.hidden {
                        Button(words("Health_ShowAgain")) { change { $0.showDuplicates(Bridge.Ids([id])) } }
                            .buttonStyle(FilledButtonStyle()).accessibilityLabel("\(words("Health_ShowAgain")), \(path)")
                    }
                }
                .padding(.leading, 12)
            }
        }
        .padding(EdgeInsets(top: 8, leading: 0, bottom: 4, trailing: 0))
    }

    private func what(_ copy: Server.LibraryDuplicate) -> String {
        let format = Server.LibraryAlbumFormat(format: copy.track.format, bitsPerSample: copy.bitsPerSample, sampleRate: copy.sampleRate, tracks: 1)
        let size = String(format: "%.1f MB", Double(copy.size) / 1_048_576)
        return [String(Bridge.formatLabel(format)), size, model.words.counted("Health_Plays", Int(copy.plays)),
                copy.hidden ? model.words("Health_Hidden") : ""].filter { !$0.isEmpty }.joined(separator: " · ")
    }
}
