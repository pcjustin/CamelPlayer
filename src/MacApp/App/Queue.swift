// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import SwiftUI

/// The queue of the zone the window follows, whose rows are made as they are shown.
@MainActor
@Observable
final class PlayQueue {
    let rows = RowStore()
    private(set) var ids: [UInt64] = []
    @ObservationIgnored private var entries = Server.QueueEntries()
    /// The entries' places as the rows have them; nothing while they are in the Server's order.
    @ObservationIgnored private var order: [Int]?
    @ObservationIgnored private var taken: (zone: String, revision: UInt64, marks: UInt64, current: UInt64)?

    func take(_ snapshot: Server.Snapshot) {
        let next = (zone: String(snapshot.selectedZone), revision: snapshot.queue.revision, marks: snapshot.queue.marks,
                    current: snapshot.queueEntryId)
        if let taken, taken == next { return }
        entries = snapshot.queue.entries
        if taken?.zone != next.zone || taken?.revision != next.revision {
            let ids = Array(Bridge.entryIds(entries))
            let same = order == nil && ids == self.ids
            (self.ids, order) = (ids, nil)
            taken = next
            show(same: same)
        } else {
            taken = next
            show(same: true)
        }
    }

    /// Moves the rows before the one now at `target`, ahead of the Server.
    func move(_ indexes: IndexSet, to target: Int) {
        let places = order ?? Array(ids.indices)
        order = PlaylistStore.moved(places, indexes, to: target).0
        ids = PlaylistStore.moved(ids, indexes, to: target).0
        show(same: false)
    }

    private func show(same: Bool) {
        rows.show(ids.count, same: same) { [unowned self] index in row(order?[index] ?? index) }
    }

    private func row(_ place: Int) -> Row {
        let entry = Bridge.entryAt(entries, Int64(place))
        let path = String(Bridge.pathOf(entry))
        return Row(id: Int64(entry.id), value: path, title: entry.title.empty() ? fileTitle(path) : String(entry.title),
                   subtitle: String(entry.artist), file: entry.file, favorite: entry.favorite, current: entry.id == taken?.current,
                   automatic: entry.automatic)
    }
}

extension AppModel {
    private func entryIds(_ indexes: IndexSet) -> Bridge.EntryIds {
        Bridge.EntryIds(indexes.filter(queue.ids.indices.contains).map { queue.ids[$0] })
    }

    func playEntry(_ index: Int) {
        var command = Server.Command()
        command.kind = .QueueSelect
        command.entryId = queue.ids[index]
        submit(command)
    }

    func removeEntries(_ indexes: IndexSet) {
        var command = Server.Command()
        command.kind = .QueueRemove
        command.entryIds = entryIds(indexes)
        submit(command)
    }

    func moveEntries(_ indexes: IndexSet, to target: Int) {
        let before = queue.ids
        guard indexes.allSatisfy(before.indices.contains), target <= before.count else { return }
        queue.move(indexes, to: target)
        guard queue.ids != before else { return }
        var command = Server.Command()
        command.kind = .QueueReorder
        command.entryIds = Bridge.EntryIds(queue.ids)
        submit(command)
    }

    /// Can be undone, as a playlist's changes can: the entries come back, and the one playing plays on where it was.
    func clearQueue() {
        guard let link else { return }
        let cleared = ui.clearedQueue(link.snapshot)
        submit(.QueueClear)
        if !cleared.sources.empty() { show(Notice(title: words("Queue_Cleared"), cleared: Handed(value: cleared))) }
    }

    func undoClear(_ cleared: Handed<ui.ClearedQueue>) {
        notice = nil
        for command in ui.undoCommands(cleared.value) { submit(command) }
        // Once the Server shows them, they take their places around the entry clearing kept.
        Task {
            await link?.waitIdle()
            if let link, let reorder = ui.undoReorder(cleared.value, link.now).value { submit(reorder) }
        }
    }

    func saveQueue() async {
        let format = DateFormatter()
        (format.locale, format.dateFormat) = (Locale(identifier: "en_US_POSIX"), "yyyy-MM-dd HH:mm")
        let date = format.string(from: .now)
        _ = await saveQueue(named: "\(words("Queue_DefaultName")) \(date)")
    }

    /// Whether the zone's queue, or the selected one's, is a playlist now.
    func saveQueue(named name: String, zone: String = "") async -> Bool {
        do {
            guard let change = try await link?.read({ bridge, _ in bridge.saveQueue(std.string(name), std.string(zone)) }) else { return false }
            await readPlaylists()
            reloads += 1
            show(told(change, created: true))
            return true
        } catch {
            show(Notice(kind: .failed, title: words("Queue_SaveFailed")))
            return false
        }
    }

    func queueMenu() -> [MenuEntry] {
        let others = transferEntries(from: String(shown.selectedZone))
        return [
            MenuEntry(title: words("Queue_Autoplay.Text"), checked: settings.autoplay) { self.change { $0.autoplay.toggle() } },
            .separator,
            MenuEntry(title: words("Queue_Transfer.Text"), icon: .arrowSwap, enabled: !queue.ids.isEmpty && !others.isEmpty, children: others),
            MenuEntry(title: words("Queue_Save.Text"), icon: .save) { Task { await self.saveQueue() } },
            MenuEntry(title: words("Queue_Clear.Text"), icon: .delete) { self.clearQueue() },
        ]
    }

    func entryMenu(_ row: Row, _ indexes: IndexSet) -> [MenuEntry] {
        let selection = Selection(store: queue.rows, indexes: indexes), total = queue.ids.count
        let ids = queue.ids
        // Another device may change the queue while the menu is open.
        func step(_ by: Int) {
            if queue.ids == ids, let target = steppedTarget(indexes, by, of: total) { moveEntries(indexes, to: target) }
        }
        return [
            MenuEntry(title: words("Dsp_MoveUp"), icon: .chevronUp, enabled: steppedTarget(indexes, -1, of: total) != nil) { step(-1) },
            MenuEntry(title: words("Dsp_MoveDown"), icon: .chevronDown, enabled: steppedTarget(indexes, 1, of: total) != nil) { step(1) },
            .separator,
        ] + playlistEntries(selection) { .init(.Path, value: $0.value) } + [.separator] + trackMarks(selection) + detailsEntries(row)
    }
}

struct QueuePanel: View {
    let model: AppModel
    let close: () -> Void
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words, count = model.queue.ids.count
        VStack(alignment: .leading, spacing: MainWindowSize.QueuePanel.rowSpacing) {
            HStack(alignment: .top, spacing: 4) {
                VStack(alignment: .leading, spacing: 0) {
                    Text(words("Queue_Title.Text")).font(TextStyle.subtitle.font).accessibilityAddTraits(.isHeader)
                    Text(words.counted("Library_Tracks", count)).font(TextStyle.caption.font)
                        .foregroundStyle(look.color(.textFillColorSecondary))
                }
                Spacer(minLength: 0)
                MenuButton(style: RoundButtonStyle(size: 36), entries: model.queueMenu) { Icon.moreHorizontal.text(size: 14) }
                    .help(words("Queue_More.ToolTipService.ToolTip")).accessibilityLabel(words("Queue_More.AutomationProperties.Name"))
                Button(action: close) { Icon.dismiss.text(size: 14) }.buttonStyle(RoundButtonStyle(size: 36))
                    .help(words("Queue_ClosePanel.ToolTipService.ToolTip")).accessibilityLabel(words("Queue_ClosePanel.AutomationProperties.Name"))
            }
            .padding(.trailing, 8)
            if count == 0 {
                Text(words("Queue_Empty.Text")).foregroundStyle(look.color(.textFillColorSecondary))
                    .fixedSize(horizontal: false, vertical: true).padding(.trailing, 8)
                Spacer(minLength: 0)
            } else {
                RowTable(model: model, rows: model.queue.rows, style: .queue, name: words("Queue_Title.Text"), actions: RowActions(
                    open: { index, _ in model.playEntry(index) }, doubleClick: true,
                    menu: { row, indexes in NSMenu(model.entryMenu(row, indexes)) },
                    remove: { model.removeEntries($0) }, move: { model.moveEntries($0, to: $1) }))
            }
        }
        .padding(MainWindowSize.QueuePanel.padding)
        .frame(width: 360)
        .frame(maxHeight: .infinity, alignment: .topLeading)
        .background(look.color(.layerFillColorDefault))
        .overlay(alignment: .leading) { Rectangle().fill(look.color(.cardStrokeColorDefault)).frame(width: 1) }
    }
}
