// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import SwiftUI

/// A line of text ready to draw, ending in "…" where it did not fit.
struct DrawnLine {
    let line: CTLine
    let width: CGFloat
    let cut: Bool
    /// An icon, whose contours smoothing would thicken unevenly.
    private var plain = false

    init(_ text: String, _ font: CTFont, _ color: NSColor, within room: CGFloat = .infinity) {
        let attributes: [NSAttributedString.Key: Any] = [
            .init(kCTFontAttributeName as String): font, .init(kCTForegroundColorAttributeName as String): color.cgColor,
        ]
        let whole = CTLineCreateWithAttributedString(NSAttributedString(string: text, attributes: attributes))
        let natural = CTLineGetTypographicBounds(whole, nil, nil, nil)
        cut = natural > room + 0.5
        if cut {
            let mark = CTLineCreateWithAttributedString(NSAttributedString(string: "…", attributes: attributes))
            line = CTLineCreateTruncatedLine(whole, max(room, 0), .end, mark) ?? mark
            width = min(CTLineGetTypographicBounds(line, nil, nil, nil), max(room, 0))
        } else {
            (line, width) = (whole, natural)
        }
    }

    init(_ text: String, _ style: TextStyle, _ color: NSColor, within room: CGFloat = .infinity) {
        self.init(text, style.nsFont, color, within: room)
    }

    init(_ icon: Icon, size: CGFloat, _ color: NSColor) {
        self.init(icon.character, icon.ctFont(size: size), color)
        plain = true
    }

    /// In a flipped view, its middle at `y`.
    func draw(x: CGFloat, middle y: CGFloat, in context: CGContext) {
        var ascent: CGFloat = 0, descent: CGFloat = 0
        _ = CTLineGetTypographicBounds(line, &ascent, &descent, nil)
        context.textMatrix = CGAffineTransform(scaleX: 1, y: -1)
        context.textPosition = CGPoint(x: x, y: y + (ascent - descent) / 2)
        if plain { context.setShouldSmoothFonts(false) }
        CTLineDraw(line, context)
        if plain { context.setShouldSmoothFonts(true) }
    }
}

extension TextStyle {
    var nsFont: NSFont { .systemFont(ofSize: size, weight: weight == .semibold ? .semibold : .regular) }
}

/// The proportions of the title, artist and album columns.
struct Columns: Equatable {
    var title = 3.0, artist = 2.0, album = 2.0

    static let narrowest = 80.0

    /// With the boundary after column `left` moved by `by` points, the columns being `widths` wide; a column keeps room for
    /// a few characters.
    static func moved(_ widths: [CGFloat], _ left: Int, by: CGFloat) -> Columns? {
        let pair = widths[left] + widths[left + 1]
        guard pair >= 2 * narrowest else { return nil }
        var out = widths
        out[left] = min(max(widths[left] + by, narrowest), pair - narrowest)
        out[left + 1] = pair - out[left]
        return Columns(title: out[0], artist: out[1], album: out[2])
    }
}

/// Where a track list's columns lie, the same in its rows and its header.
struct ColumnLayout {
    static let left: CGFloat = 16, right: CGFloat = 12, spacing: CGFloat = 16
    let title, artist, album, heart, trailing: CGRect

    init(width: CGFloat, height: CGFloat = 40, columns: Columns, style: RowStyle, heart: CGFloat, trailing: CGFloat) {
        let start = Self.left + (style.status > 0 ? style.status + Self.spacing : 0)
        let room = max(0, width - start - Self.right - 4 * Self.spacing - heart - trailing)
        let sum = columns.title + columns.artist + columns.album
        var x = start
        func next(_ width: CGFloat) -> CGRect {
            defer { x += width + Self.spacing }
            return CGRect(x: x, y: 0, width: width, height: height)
        }
        title = next(room * columns.title / sum)
        artist = next(room * columns.artist / sum)
        album = next(room * columns.album / sum)
        self.heart = next(heart)
        self.trailing = next(trailing)
    }
}

struct RowStyle: Equatable {
    /// A column before the title with the playing mark or an entry's warning.
    var status: CGFloat = 0
    var heart: CGFloat = 32
    var trailing: CGFloat = 72
    var avatar = false
    var playlist = false
    /// An entry's title over its artist, with a button that removes it.
    var queue = false
    /// A folder's subfolders and tracks with their pictures.
    var folders = false
    /// A line of the folder tree.
    var tree = false

    static let tracks = RowStyle()
    /// A period's plays, of tracks that may be gone.
    static let played = RowStyle(status: 20, heart: 0)
    static let found = RowStyle(heart: 0)
    static let groups = RowStyle(avatar: true)
    static let entries = RowStyle(status: 20, heart: 40, trailing: 96)
    static let playlists = RowStyle(playlist: true)
    static let queue = RowStyle(queue: true)
    static let folders = RowStyle(trailing: 56, folders: true)
    static let tree = RowStyle(tree: true)

    var height: CGFloat { tree ? 32 : folders ? 52 : avatar || queue ? 44 : 40 }
}

struct RowActions {
    var open: (Int, Row) -> Void
    var doubleClick = false
    /// What a double click and Return do where a click does something else.
    var play: ((Int, Row) -> Void)?
    /// Opens or closes the folder at the index, giving the row to go to.
    var fold: ((Int, Bool) -> Int?)?
    var menu: (Row, IndexSet) -> NSMenu? = { _, _ in nil }
    var heart: (Row) -> Void = { _ in }
    var artist: (String) -> Void = { _ in }
    var remove: ((IndexSet) -> Void)?
    /// The rows go before the one now at the index.
    var move: ((IndexSet, Int) -> Void)?
}

/// Asks a list to bring a row to its top.
struct Reveal: Equatable {
    var id = 0
    var index = 0
    var select = false
}

/// Where the list shown is scrolled, kept for Back.
@MainActor
final class ListPosition {
    var offset: () -> CGFloat = { 0 }
    var restore: CGFloat = 0

    func follow(_ scroll: NSScrollView) {
        offset = { [weak scroll] in scroll?.contentView.bounds.minY ?? 0 }
    }

    /// Once the rows are there and laid out.
    func apply(to scroll: NSScrollView) {
        guard restore > 0 else { return }
        scroll.layoutSubtreeIfNeeded()
        guard let list = scroll.documentView, list.frame.height >= restore + scroll.contentView.bounds.height - 1 else { return }
        scroll.contentView.scroll(to: NSPoint(x: 0, y: restore))
        scroll.reflectScrolledClipView(scroll.contentView)
        restore = 0
    }
}

/// A long list: one view a row, which draws its texts itself, as a text field a cell drops frames on a fast scroll
/// (docs/reports/Mac-track-list-2026-12-19.md). `header` and `footer` scroll with the rows.
struct RowTable: NSViewRepresentable {
    let model: AppModel
    let rows: RowStore
    var style = RowStyle.tracks
    let name: String
    var reveal = Reveal()
    let actions: RowActions
    var header: AnyView?
    var footer: AnyView?

    func makeCoordinator() -> Coordinator { Coordinator(self) }

    func makeNSView(context: Context) -> NSScrollView {
        let scroll = NSScrollView(), table = context.coordinator.table
        scroll.documentView = table
        scroll.hasVerticalScroller = true
        scroll.scrollerStyle = .overlay // the column headers over the list are as wide as its rows
        scroll.drawsBackground = false
        if !style.queue { model.position.follow(scroll) }
        context.coordinator.adopt(rows)
        return scroll
    }

    func updateNSView(_ scroll: NSScrollView, context: Context) {
        context.coordinator.update(self, look: context.environment.look)
    }

    static func dismantleNSView(_ scroll: NSScrollView, coordinator: Coordinator) { (coordinator.rows.arrived, coordinator.rows.spliced) = (nil, nil) }

    @MainActor
    final class Coordinator: NSObject, NSTableViewDataSource, NSTableViewDelegate {
        private(set) var parent: RowTable
        private(set) var rows: RowStore
        let table = Table()
        private var context: RowContext
        private var reveal: Reveal
        private let header = NSHostingController(rootView: AnyView(EmptyView()))
        private let footer = NSHostingController(rootView: AnyView(EmptyView()))
        private static let drag = NSPasteboard.PasteboardType("io.github.pcjustin.CamelPlayer.rows")

        init(_ parent: RowTable) {
            self.parent = parent
            (rows, reveal) = (parent.rows, parent.reveal)
            context = RowContext(model: parent.model, look: parent.model.look, style: parent.style)
            super.init()
            table.owner = self
            table.headerView = nil
            table.style = .plain
            table.backgroundColor = .clear
            table.intercellSpacing = .zero
            table.allowsMultipleSelection = !parent.style.playlist
            table.allowsTypeSelect = false
            table.focusRingType = .none
            table.columnAutoresizingStyle = .uniformColumnAutoresizingStyle
            table.addTableColumn(NSTableColumn(identifier: .init("row")))
            table.rowHeight = parent.style.height
            table.usesAutomaticRowHeights = false
            table.target = self
            table.action = #selector(clicked)
            table.doubleAction = #selector(doubleClicked)
            table.dataSource = self
            table.delegate = self
            if parent.actions.move != nil { table.registerForDraggedTypes([Self.drag]) }
        }

        func adopt(_ rows: RowStore) {
            (self.rows.arrived, self.rows.spliced) = (nil, nil)
            self.rows = rows
            rows.arrived = { [weak self] in self?.arrived($0) }
            rows.spliced = { [weak self] in self?.spliced($0, $1) }
            table.reloadData()
            restore()
        }

        func update(_ parent: RowTable, look: Look) {
            let another = parent.rows !== rows
            self.parent = parent
            table.setAccessibilityLabel(parent.name)
            for (host, view) in [(header, parent.header), (footer, parent.footer)] {
                guard let view else { continue }
                host.rootView = AnyView(view.font(TextStyle.body.font).foregroundStyle(look.color(.textFillColorPrimary))
                    .tint(look.color(.accentFillColorDefault)).environment(\.look, look))
            }
            let next = RowContext(model: parent.model, look: look, style: parent.style)
            let changed = next != context
            context = next
            if another {
                table.deselectAll(nil)
                adopt(parent.rows)
                table.scroll(.zero)
            } else if changed {
                show(0..<rows.total)
            }
            fit()
            restore()
            if parent.reveal != reveal {
                reveal = parent.reveal
                bring(reveal.index, select: reveal.select)
            }
        }

        private var before: Int { parent.header == nil ? 0 : 1 }
        /// The row of the listing at a row of the table.
        private func index(_ line: Int) -> Int? {
            let index = line - before
            return index >= 0 && index < rows.total ? index : nil
        }
        private func indexes(_ lines: IndexSet) -> IndexSet { IndexSet(lines.compactMap(index)) }

        private func arrived(_ range: Range<Int>?) {
            if let range { return show(range) }
            table.reloadData()
            restore()
        }

        private func spliced(_ range: Range<Int>, _ count: Int) {
            if range.count == count { return show(range) }
            table.beginUpdates()
            table.removeRows(at: IndexSet(range.map { $0 + before }))
            table.insertRows(at: IndexSet(range.lowerBound + before..<range.lowerBound + before + count))
            table.endUpdates()
        }

        private func restore() { if !parent.style.queue, rows.loaded, rows.total > 0, let scroll = table.enclosingScrollView { parent.model.position.apply(to: scroll) } }

        private func show(_ range: Range<Int>) {
            let seen = table.rows(in: table.visibleRect)
            for line in seen.location..<(seen.location + seen.length) {
                guard let index = index(line), range.contains(index) else { continue }
                (table.rowView(atRow: line, makeIfNecessary: false) as? RowView)?.show(rows[index], context)
            }
        }

        private func bring(_ index: Int, select: Bool) {
            guard index < rows.total, let scroll = table.enclosingScrollView else { return }
            let line = index + before
            if select { table.selectRowIndexes([line], byExtendingSelection: false) }
            let top = min(table.rect(ofRow: line).minY, max(0, table.bounds.height - scroll.contentView.bounds.height))
            scroll.contentView.scroll(to: NSPoint(x: 0, y: top))
            scroll.reflectScrolledClipView(scroll.contentView)
        }

        // MARK: The table's questions

        /// Only a list with a header or footer has rows of other heights, which are asked for one by one.
        override func responds(to selector: Selector!) -> Bool {
            if selector == #selector(NSTableViewDelegate.tableView(_:heightOfRow:)) {
                return MainActor.assumeIsolated { parent.header != nil || parent.footer != nil }
            }
            return super.responds(to: selector)
        }

        private var heights: (header: CGFloat, footer: CGFloat) = (1, 1)

        /// Gives the header and the footer the height their views take.
        func fit() {
            let width = table.bounds.width
            guard width > 0, parent.header != nil || parent.footer != nil else { return }
            func height(_ host: NSHostingController<AnyView>, _ view: AnyView?) -> CGFloat {
                view == nil ? 1 : max(1, host.sizeThatFits(in: CGSize(width: width, height: .greatestFiniteMagnitude)).height)
            }
            let next = (height(header, parent.header), height(footer, parent.footer))
            guard next != heights else { return }
            heights = next
            NSAnimationContext.runAnimationGroup {
                $0.duration = 0
                table.noteHeightOfRows(withIndexesChanged: [0, max(0, table.numberOfRows - 1)])
            }
        }

        func numberOfRows(in _: NSTableView) -> Int { rows.total + before + (parent.footer == nil ? 0 : 1) }

        func tableView(_ table: NSTableView, heightOfRow line: Int) -> CGFloat {
            if line == 0, parent.header != nil { return heights.header }
            return line == rows.total + before ? heights.footer : parent.style.height
        }

        func tableView(_: NSTableView, rowViewForRow line: Int) -> NSTableRowView? {
            guard let index = index(line) else { return PlainRowView() }
            let id = NSUserInterfaceItemIdentifier("row")
            let view = table.makeView(withIdentifier: id, owner: nil) as? RowView ?? {
                let view = RowView()
                view.identifier = id
                view.table = table
                return view
            }()
            view.show(rows[index], context)
            return view
        }

        func tableView(_: NSTableView, viewFor _: NSTableColumn?, row line: Int) -> NSView? {
            if index(line) != nil { return nil }
            return line == 0 && parent.header != nil ? header.view : footer.view
        }

        func tableView(_: NSTableView, selectionIndexesForProposedSelection lines: IndexSet) -> IndexSet {
            IndexSet(indexes(lines).map { $0 + before })
        }

        func tableViewColumnDidResize(_: Notification) { fit() }

        // MARK: What a click or a key does

        @objc private func clicked() {
            let selecting = NSApp.currentEvent?.modifierFlags.intersection([.command, .shift]).isEmpty == false
            if !parent.actions.doubleClick, !selecting { open(table.clickedRow) }
        }

        @objc private func doubleClicked() { if parent.actions.doubleClick { open(table.clickedRow) } else if parent.actions.play != nil { play(table.clickedRow) } }

        func open(_ line: Int) { if let index = index(line), let row = rows[index] { parent.actions.open(index, row) } }

        private func play(_ line: Int) { if let index = index(line), let row = rows[index] { parent.actions.play?(index, row) } }

        /// A screen reader's press, which also plays a track a click only selects.
        func press(_ line: Int) {
            if parent.actions.play != nil, let index = index(line), rows[index]?.folder == false { play(line) } else { open(line) }
        }

        func heart(_ line: Int) { if let index = index(line), let row = rows[index], row.file != 0 { parent.actions.heart(row) } }

        func remove(_ line: Int) { if let index = index(line) { parent.actions.remove?([index]) } }

        func artist(_ name: String) { parent.actions.artist(name) }

        /// On the rows selected when the one clicked is among them, otherwise on it alone.
        func menu(_ line: Int) -> NSMenu? {
            guard let index = index(line), let row = rows[index] else { return nil }
            let selected = indexes(table.selectedRowIndexes)
            return parent.actions.menu(row, selected.contains(index) ? selected : [index])
        }

        /// Whether the list took the key.
        func key(_ event: NSEvent) -> Bool {
            let selected = indexes(table.selectedRowIndexes)
            guard let first = selected.first else { return false }
            let modifiers = event.modifierFlags.intersection([.command, .shift, .option, .control])
            switch (event.specialKey, modifiers) {
            case (.carriageReturn, []), (.enter, []):
                if parent.actions.play == nil { open(first + before) } else { play(first + before) }
            case (.leftArrow, []), (.rightArrow, []):
                guard let line = parent.actions.fold?(first, event.specialKey == .rightArrow) else { return false }
                table.selectRowIndexes([line + before], byExtendingSelection: false)
                table.scrollRowToVisible(line + before)
            case (.delete, []), (.deleteForward, []):
                guard let remove = parent.actions.remove else { return false }
                remove(selected)
            case (.upArrow, .option), (.downArrow, .option):
                guard parent.actions.move != nil else { return false }
                step(event.specialKey == .upArrow ? -1 : 1)
            default: return false
            }
            return true
        }

        /// ⌘I shows the file of the first track selected.
        func showDetails() -> Bool {
            guard let first = indexes(table.selectedRowIndexes).first, let row = rows[first], row.value.hasPrefix("/") || row.file != 0 else { return false }
            parent.model.showDetails(row)
            return true
        }

        /// Moves the selected rows one place, gathered together as dragging them leaves them.
        func step(_ step: Int) {
            let selected = indexes(table.selectedRowIndexes)
            if let target = steppedTarget(selected, step, of: rows.total) { move(selected, to: target) }
        }

        private func move(_ selected: IndexSet, to target: Int) {
            parent.actions.move?(selected, target)
            let first = target - selected.count(in: 0..<target)
            table.selectRowIndexes(IndexSet(first + before..<first + before + selected.count), byExtendingSelection: false)
            table.scrollRowToVisible(first + before)
        }

        // MARK: Dragging rows to another place

        func tableView(_: NSTableView, pasteboardWriterForRow line: Int) -> (any NSPasteboardWriting)? {
            guard parent.actions.move != nil, index(line) != nil else { return nil }
            let item = NSPasteboardItem()
            item.setString(String(line), forType: Self.drag)
            return item
        }

        func tableView(_: NSTableView, validateDrop info: any NSDraggingInfo, proposedRow line: Int,
                       proposedDropOperation operation: NSTableView.DropOperation) -> NSDragOperation {
            guard info.draggingSource as? NSTableView === table else { return [] }
            if operation == .on { table.setDropRow(line, dropOperation: .above) }
            return .move
        }

        func tableView(_: NSTableView, acceptDrop info: any NSDraggingInfo, row line: Int,
                       dropOperation _: NSTableView.DropOperation) -> Bool {
            let lines = info.draggingPasteboard.pasteboardItems?.compactMap { $0.string(forType: Self.drag).flatMap(Int.init) }
            guard let lines, !lines.isEmpty else { return false }
            move(indexes(IndexSet(lines)), to: max(0, line - before))
            return true
        }
    }

    final class Table: NSTableView {
        weak var owner: Coordinator?
        private weak var hovered: RowView?

        override func updateTrackingAreas() {
            super.updateTrackingAreas()
            trackingAreas.filter { $0.owner === self }.forEach(removeTrackingArea)
            addTrackingArea(NSTrackingArea(rect: .zero, options: [.mouseMoved, .mouseEnteredAndExited, .activeInKeyWindow, .inVisibleRect],
                                           owner: self))
        }

        override func mouseMoved(with event: NSEvent) { hover(event) }
        override func mouseEntered(with event: NSEvent) { hover(event) }
        override func mouseExited(with event: NSEvent) { hover(nil) }
        override func scrollWheel(with event: NSEvent) {
            super.scrollWheel(with: event)
            hover(event)
        }

        private func hover(_ event: NSEvent?) {
            let over = event.flatMap { view(under: $0) }
            if hovered !== over { hovered?.pointer = nil }
            hovered = over
            if let event, let over { over.pointer = over.convert(event.locationInWindow, from: nil) }
        }

        private func view(under event: NSEvent) -> RowView? {
            let line = row(at: convert(event.locationInWindow, from: nil))
            return line < 0 ? nil : rowView(atRow: line, makeIfNecessary: false) as? RowView
        }

        override func mouseDown(with event: NSEvent) {
            guard let view = view(under: event) else { return super.mouseDown(with: event) }
            switch view.role(at: view.convert(event.locationInWindow, from: nil)) {
            case .heart: owner?.heart(row(for: view))
            case .remove: owner?.remove(row(for: view))
            case .name(let name): owner?.artist(name)
            case .text: super.mouseDown(with: event)
            }
        }

        override func menu(for event: NSEvent) -> NSMenu? {
            owner?.menu(row(at: convert(event.locationInWindow, from: nil)))
        }

        override func performKeyEquivalent(with event: NSEvent) -> Bool {
            let mine = window?.firstResponder === self && event.charactersIgnoringModifiers == "i"
                && event.modifierFlags.intersection([.command, .shift, .option, .control]) == .command
            return mine && owner?.showDetails() == true || super.performKeyEquivalent(with: event)
        }

        override func keyDown(with event: NSEvent) { if owner?.key(event) != true { super.keyDown(with: event) } }
    }
}

/// What every row of a list is drawn with.
@MainActor
struct RowContext: Equatable {
    let playing: Playing
    let columns: Columns
    let look: Look
    let style: RowStyle
    let words: Words

    init(model: AppModel, look: Look, style: RowStyle) {
        (playing, columns, words) = (model.playing, model.columns, model.words)
        (self.look, self.style) = (look, style)
    }

    nonisolated static func == (a: RowContext, b: RowContext) -> Bool {
        a.playing == b.playing && a.columns == b.columns && a.look == b.look && a.style == b.style
            && a.words.language == b.words.language
    }
}

private final class PlainRowView: NSTableRowView {
    override func drawBackground(in _: NSRect) {}
    override func drawSelection(in _: NSRect) {}
}

/// One row of a list, drawing its own texts, heart and marks.
final class RowView: NSTableRowView {
    enum Role: Equatable { case text, heart, remove, name(String) }

    private struct Part {
        let role: Role
        let rect: CGRect
        let line: DrawnLine
        /// Shown under a pointer at rest: the whole text of one cut short, or what an icon means.
        var tip = ""
        /// How far above the middle of the row its middle is.
        var rise: CGFloat = 0
    }

    weak var table: RowTable.Table?
    private var row: Row?
    private var context: RowContext?
    private var parts: [Part] = []
    private var picture: CGImage?
    private var source: Artwork.Source?
    private var loading: Task<Void, Never>?
    var pointer: CGPoint? { didSet { hoverChanged(oldValue) } }

    func show(_ row: Row?, _ context: RowContext) {
        guard row != self.row || context != self.context else { return }
        let source = source(row, context.style)
        if source != self.source { loadPicture(source) }
        (self.row, self.context) = (row, context)
        arrange()
        describe()
    }

    override func setFrameSize(_ size: NSSize) {
        let wider = size.width != frame.width
        super.setFrameSize(size)
        if wider { arrange() }
    }

    private func source(_ row: Row?, _ style: RowStyle) -> Artwork.Source? {
        guard let row else { return nil }
        if style.folders { return row.folder ? .folder(row.id) : .track(row.value) }
        return style.avatar && !row.value.isEmpty ? .artist(row.value) : nil
    }

    private func loadPicture(_ source: Artwork.Source?) {
        loading?.cancel()
        (self.source, picture) = (source, nil)
        guard let source, let artwork = table?.owner?.parent.model.artwork else { return }
        picture = artwork.last(source)
        loading = Task { [weak self] in
            let found = await artwork.image(source)
            guard !Task.isCancelled, let self, found !== picture else { return }
            picture = found
            needsDisplay = true
        }
    }

    private var isPlaying: Bool {
        guard let row, let context else { return false }
        if context.style.queue { return row.current }
        let playing = context.playing
        return row.folder ? playing.folders.contains(row.id) : row.file != 0 && row.file == playing.file
    }

    // MARK: Layout

    private func arrange() {
        parts = []
        needsDisplay = true
        guard let row, let context, bounds.width > 0 else { return }
        let look = context.look, style = context.style, playing = isPlaying
        let primary = look.nsColor(.textFillColorPrimary), secondary = look.nsColor(.textFillColorSecondary)
        let accent = look.nsColor(.accentTextFillColorPrimary)
        if style.queue { return arrangeEntry(row, playing, primary, secondary, accent) }
        if style.tree { return arrangeLine(row, playing, primary, secondary, accent) }
        if style.folders { return arrangeFolder(row, playing, primary, secondary, accent) }
        let trailing = DrawnLine(row.trailing, .body, secondary)
        let layout = ColumnLayout(width: bounds.width, columns: context.columns, style: style, heart: row.marks ? style.heart : 0,
                                  trailing: max(style.trailing, trailing.width))
        func add(_ line: DrawnLine, _ x: CGFloat, _ role: Role = .text, _ whole: String = "") {
            parts.append(Part(role: role, rect: CGRect(x: x, y: 0, width: line.width, height: bounds.height), line: line,
                              tip: line.cut ? whole : ""))
        }
        let mark = DrawnLine(context.playing.paused ? Icon.pause : .speaker2, size: 14, accent)
        if style.status > 0 {
            if playing { add(mark, ColumnLayout.left) }
            else if row.unavailable {
                add(DrawnLine(.warning, size: 14, look.nsColor(.systemFillColorCaution)), ColumnLayout.left)
                parts[0].tip = context.words(style.heart > 0 ? "Playlist_UnavailableIcon.ToolTipService.ToolTip"
                                                             : "Home_UnavailableIcon.ToolTipService.ToolTip")
            }
        }
        // The title takes the columns the row leaves empty, as on an album with one artist.
        var title = layout.title
        if style.playlist || row.subtitle.isEmpty && row.detail.isEmpty { title.size.width = layout.album.maxX - title.minX }
        if style.playlist {
            let icon = DrawnLine(.musicNote1, size: 20, secondary)
            add(icon, title.minX)
            title = title.divided(atDistance: 36, from: .minXEdge).remainder
        }
        if style.avatar { title = title.divided(atDistance: 44, from: .minXEdge).remainder }
        if style.status == 0, playing || !row.number.isEmpty {
            let lead = playing ? mark : DrawnLine(row.number, .body, primary)
            add(lead, title.minX)
            title = title.divided(atDistance: lead.width + 6, from: .minXEdge).remainder
        }
        add(DrawnLine(row.title, playing ? .bodyStrong : .body, playing ? accent : primary, within: title.width), title.minX, .text,
            row.title)
        if row.credit.isEmpty {
            add(DrawnLine(row.subtitle, .body, secondary, within: layout.artist.width), layout.artist.minX, .text, row.subtitle)
        } else {
            let room = row.detail.isEmpty ? layout.album.maxX : layout.artist.maxX
            var x = layout.artist.minX
            for part in row.credit where x < room {
                let line = DrawnLine(part.text, .body, secondary, within: room - x)
                add(line, x, part.opens ? .name(part.text) : .text, row.subtitle)
                if line.cut { break }
                x += line.width
            }
        }
        add(DrawnLine(row.detail, .body, secondary, within: layout.album.width), layout.album.minX, .text, row.detail)
        if row.marks {
            let heart = DrawnLine(row.favorite ? Icon.heartFilled : .heart, size: 14, primary)
            parts.append(Part(role: .heart, rect: layout.heart.offsetBy(dx: 0, dy: 0), line: heart))
        }
        add(trailing, layout.trailing.maxX - trailing.width)
    }

    private func arrangeEntry(_ row: Row, _ current: Bool, _ primary: NSColor, _ secondary: NSColor, _ accent: NSColor) {
        func add(_ line: DrawnLine, _ rect: CGRect, _ role: Role = .text, _ whole: String = "", rise: CGFloat = 0) {
            parts.append(Part(role: role, rect: rect, line: line, tip: line.cut ? whole : "", rise: rise))
        }
        func column(_ x: CGFloat, _ width: CGFloat) -> CGRect { CGRect(x: x, y: 0, width: width, height: bounds.height) }
        if current { add(DrawnLine(.speaker2, size: 14, accent), column(12, 20)) }
        else if row.automatic {
            add(DrawnLine(.arrowShuffle, size: 12, secondary), column(12, 20))
            parts[0].tip = context?.words("Queue_AutomaticIcon.ToolTipService.ToolTip") ?? ""
        }
        var end = bounds.width - 12 - 32
        add(DrawnLine(.dismiss, size: 12, primary), column(end, 32), .remove)
        if row.favorite {
            end -= 8 + 12
            add(DrawnLine(.heartFilled, size: 12, accent), column(end, 12))
        }
        let text = column(40, max(0, end - 8 - 40)), both = !row.subtitle.isEmpty
        let title = DrawnLine(row.title, current ? .bodyStrong : .body, current ? accent : primary, within: text.width)
        let halves = both ? text.divided(atDistance: 24, from: .minYEdge) : (slice: text, remainder: .zero)
        add(title, halves.slice, .text, row.title, rise: both ? 8 : 0)
        if both { add(DrawnLine(row.subtitle, .caption, secondary, within: text.width), halves.remainder, .text, row.subtitle, rise: -10) }
    }

    private func add(_ line: DrawnLine, _ x: CGFloat, _ whole: String = "", rise: CGFloat = 0) {
        parts.append(Part(role: .text, rect: CGRect(x: x, y: 0, width: line.width, height: bounds.height), line: line,
                          tip: line.cut ? whole : "", rise: rise))
    }

    private func mark(_ size: CGFloat, _ color: NSColor) -> DrawnLine {
        DrawnLine(context?.playing.paused == true ? Icon.pause : .speaker2, size: size, color)
    }

    private func arrangeLine(_ row: Row, _ playing: Bool, _ primary: NSColor, _ secondary: NSColor, _ accent: NSColor) {
        let left = ColumnLayout.left + 20 * CGFloat(row.depth)
        if row.folder { add(DrawnLine(row.expanded ? .chevronDown : .chevronRight, size: 10, primary), left) }
        add(playing ? mark(16, accent) : DrawnLine(row.folder ? .folder : .musicNote2, size: 16, secondary), left + 24)
        let room = bounds.width - ColumnLayout.right - left - 48
        let title = DrawnLine(row.title, playing ? .bodyStrong : .body, playing ? accent : primary, within: room)
        add(title, left + 48, row.title)
        add(DrawnLine(row.detail, .body, secondary, within: max(0, room - title.width - 4)), left + 48 + title.width + 4)
    }

    private static let cover: CGFloat = 40

    private func arrangeFolder(_ row: Row, _ playing: Bool, _ primary: NSColor, _ secondary: NSColor, _ accent: NSColor) {
        var x = ColumnLayout.left + Self.cover + ColumnLayout.spacing
        func title(_ room: CGFloat, over caption: String) {
            add(DrawnLine(row.title, playing ? .bodyStrong : .body, playing ? accent : primary, within: room), x, row.title,
                rise: caption.isEmpty ? 0 : 8)
            add(DrawnLine(caption, .caption, secondary, within: room), x, caption, rise: -10)
        }
        guard !row.folder else { return title(bounds.width - x - ColumnLayout.right, over: row.subtitle) }
        let number = playing ? mark(14, accent) : DrawnLine(row.number, .body, secondary)
        let trailing = DrawnLine(row.trailing, .body, secondary)
        let place = max(28, number.width), last = max(56, trailing.width)
        add(number, x + place - number.width)
        x += place + ColumnLayout.spacing
        let part = max(0, bounds.width - x - ColumnLayout.right - last - 3 * ColumnLayout.spacing) / 7
        title(3 * part, over: row.fileName)
        x += 3 * part + ColumnLayout.spacing
        for text in [row.subtitle, row.detail] {
            add(DrawnLine(text, .body, secondary, within: 2 * part), x, text)
            x += 2 * part + ColumnLayout.spacing
        }
        add(trailing, bounds.width - ColumnLayout.right - trailing.width)
    }

    var tips: [String] { parts.map(\.tip).filter { !$0.isEmpty } }

    func role(at point: CGPoint) -> Role { parts.last { $0.role != .text && $0.rect.contains(point) }?.role ?? .text }

    private func hoverChanged(_ before: CGPoint?) {
        let was = before.map(role(at:)), now = pointer.map(role(at:))
        if was != now { needsDisplay = true }
        guard (before == nil) != (pointer == nil) else { return }
        removeAllToolTips()
        if pointer != nil { for part in parts where !part.tip.isEmpty { addToolTip(part.rect, owner: part.tip as NSString, userData: nil) } }
    }

    // MARK: Drawing

    override func drawSelection(in _: NSRect) {}

    override func drawBackground(in _: NSRect) {
        guard let context, let drawing = NSGraphicsContext.current?.cgContext else { return }
        let look = context.look
        if isSelected || pointer != nil {
            look.nsColor(isSelected && pointer != nil ? .subtleFillColorTertiary : .subtleFillColorSecondary).setFill()
            NSBezierPath(roundedRect: bounds.insetBy(dx: 4, dy: 2), xRadius: Corner.control, yRadius: Corner.control).fill()
        }
        if isSelected {
            look.nsColor(.accentFillColorDefault).setFill()
            NSBezierPath(roundedRect: CGRect(x: 4, y: bounds.midY - 8, width: 3, height: 16), xRadius: 1.5, yRadius: 1.5).fill()
        }
        if context.style.avatar, let row, !row.value.isEmpty { drawAvatar(row, drawing) }
        if context.style.folders, let row { drawPicture(row, look, drawing) }
        let under = pointer.map(role(at:))
        for part in parts {
            if case .name(let name) = part.role, under == part.role {
                DrawnLine(name, .body, look.nsColor(.textFillColorPrimary), within: part.rect.width)
                    .draw(x: part.rect.minX, middle: bounds.midY, in: drawing)
                continue
            }
            if part.role == .heart {
                if under == .heart {
                    look.nsColor(.subtleFillColorSecondary).setFill()
                    NSBezierPath(roundedRect: CGRect(x: part.rect.midX - 16, y: bounds.midY - 14, width: 32, height: 28),
                                 xRadius: Corner.control, yRadius: Corner.control).fill()
                }
                part.line.draw(x: part.rect.midX - part.line.width / 2, middle: bounds.midY, in: drawing)
                continue
            }
            if part.role == .remove {
                if under == .remove {
                    look.nsColor(.subtleFillColorSecondary).setFill()
                    NSBezierPath(ovalIn: CGRect(x: part.rect.midX - 16, y: bounds.midY - 16, width: 32, height: 32)).fill()
                }
                part.line.draw(x: part.rect.midX - part.line.width / 2, middle: bounds.midY, in: drawing)
                continue
            }
            part.line.draw(x: part.rect.minX, middle: bounds.midY - part.rise, in: drawing)
        }
    }

    private func drawPicture(_ row: Row, _ look: Look, _ drawing: CGContext) {
        let square = CGRect(x: ColumnLayout.left, y: bounds.midY - Self.cover / 2, width: Self.cover, height: Self.cover)
        if let picture {
            drawing.saveGState()
            drawing.clip(to: square)
            picture.fill(square, drawing)
            drawing.restoreGState()
        } else {
            let icon = DrawnLine(row.folder ? .folder : .musicNote2, size: row.folder ? 28 : 16, look.nsColor(.textFillColorSecondary))
            icon.draw(x: square.midX - icon.width / 2, middle: square.midY, in: drawing)
        }
        guard row.folder, isPlaying else { return }
        let circle = CGRect(x: square.maxX - 13, y: square.maxY - 13, width: 17, height: 17)
        look.nsColor(.solidBackgroundFillColorTertiary).withAlphaComponent(0.85).setFill()
        NSBezierPath(ovalIn: circle).fill()
        let line = mark(11, look.nsColor(.accentTextFillColorPrimary))
        line.draw(x: circle.midX - line.width / 2, middle: circle.midY, in: drawing)
    }

    private func drawAvatar(_ row: Row, _ drawing: CGContext) {
        let circle = CGRect(x: ColumnLayout.left, y: bounds.midY - 16, width: 32, height: 32)
        Avatar.draw(row.title, picture, in: circle, font: TextStyle.bodyStrong.nsFont, drawing)
    }

    // MARK: For a screen reader

    private func describe() {
        guard let row, let context else { return setAccessibilityLabel(nil) }
        let words = context.words
        setAccessibilityLabel(row.spoken(playing: isPlaying, paused: context.playing.paused, words))
        setAccessibilityValue([row.detail, row.trailing].filter { !$0.isEmpty }.joined(separator: ", "))
        if context.style.tree {
            setAccessibilityDisclosureLevel(row.depth)
            setAccessibilityDisclosed(row.expanded)
        }
        var actions: [NSAccessibilityCustomAction] = []
        if row.marks {
            actions.append(NSAccessibilityCustomAction(name: words(row.favorite ? "Marks_FavoriteOn" : "Marks_FavoriteOff")) { [weak self] in
                self?.act { $0.heart($1) } ?? false
            })
        }
        if context.style.queue {
            actions.append(NSAccessibilityCustomAction(name: words("Queue_RemoveEntry")) { [weak self] in self?.act { $0.remove($1) } ?? false })
        }
        for part in row.credit where part.opens {
            actions.append(NSAccessibilityCustomAction(name: part.text) { [weak self] in self?.act { owner, _ in owner.artist(part.text) } ?? false })
        }
        setAccessibilityCustomActions(actions)
    }

    @discardableResult
    private func act(_ action: (RowTable.Coordinator, Int) -> Void) -> Bool {
        guard let table, let owner = table.owner else { return false }
        action(owner, table.row(for: self))
        return true
    }

    override func accessibilityPerformPress() -> Bool { act { $0.press($1) } }
    override func accessibilityPerformShowMenu() -> Bool {
        act { $0.menu($1)?.popUp(positioning: nil, at: NSPoint(x: bounds.midX, y: bounds.maxY), in: self) }
    }
}

extension Row {
    /// What a screen reader says for the row or the card.
    func spoken(playing: Bool, paused: Bool, _ words: Words) -> String {
        var said = [number.isEmpty ? title : "\(number) \(title)"]
        if !subtitle.isEmpty { said.append(subtitle) }
        if unavailable { said.append(words("Library_UnavailableMark")) }
        if current { said.append(words("Queue_CurrentMark")) }
        else if automatic { said.append(words("Queue_AutomaticMark")) }
        else if playing { said.append(words(paused ? "Library_PausedMark" : "Library_PlayingMark")) }
        return said.joined(separator: ", ")
    }
}

extension Avatar {
    /// An artist's picture in a circle, or their initial on their color.
    static func draw(_ name: String, _ picture: CGImage?, in circle: CGRect, font: NSFont, _ context: CGContext) {
        context.saveGState()
        defer { context.restoreGState() }
        context.addEllipse(in: circle)
        context.clip()
        if let picture { return picture.fill(circle, context) }
        let rgb = color(name)
        NSColor(srgbRed: CGFloat(rgb >> 16) / 255, green: CGFloat(rgb >> 8 & 0xFF) / 255, blue: CGFloat(rgb & 0xFF) / 255, alpha: 1).setFill()
        circle.fill()
        let letter = DrawnLine(initial(name), font, .white)
        letter.draw(x: circle.midX - letter.width / 2, middle: circle.midY, in: context)
    }
}

extension CGImage {
    /// Fills `rect` of a flipped view, keeping the proportions, what lies outside left to the clip.
    func fill(_ rect: CGRect, _ context: CGContext) {
        let scale = max(rect.width / CGFloat(width), rect.height / CGFloat(height))
        let size = CGSize(width: CGFloat(width) * scale, height: CGFloat(height) * scale)
        context.saveGState()
        context.interpolationQuality = .high
        context.translateBy(x: rect.midX, y: rect.midY)
        context.scaleBy(x: 1, y: -1)
        context.draw(self, in: CGRect(x: -size.width / 2, y: -size.height / 2, width: size.width, height: size.height))
        context.restoreGState()
    }
}
