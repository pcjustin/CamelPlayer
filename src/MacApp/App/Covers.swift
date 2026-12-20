// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import SwiftUI

/// How many covers share a row and how wide each is: close to 160, at least 140 points, `extra` beside each.
struct CoverFit: Equatable {
    let columns: Int
    let cover: CGFloat

    init(width: CGFloat, extra: CGFloat) {
        let room = width - 1
        let nearest = (room / (160 + extra)).rounded(), most = (room / (140 + extra)).rounded(.down)
        columns = max(1, Int(min(nearest, most)))
        cover = max(140, (room / CGFloat(columns)).rounded(.down) - extra)
    }
}

/// What every card is drawn with.
@MainActor
struct CardContext: Equatable {
    let playing: Playing
    let look: Look
    let words: Words
    /// Artists: a circle over centered texts.
    let round: Bool

    init(_ model: AppModel, round: Bool) { (playing, look, words, self.round) = (model.playing, model.look, model.words, round) }

    nonisolated static func == (a: CardContext, b: CardContext) -> Bool {
        a.playing == b.playing && a.look == b.look && a.words.language == b.words.language && a.round == b.round
    }
}

struct CardActions {
    var open: (Row) -> Void
    var menu: (Row) -> NSMenu?
}

/// An album's cover over its title and artist, or an artist's picture over their name.
final class CardView: NSView {
    /// Around the cover, within the view; the part outside `margin` shows nothing of the pointer.
    nonisolated static let padding: CGFloat = 10, margin: CGFloat = 2
    /// Beside and between the covers of a wall.
    nonisolated static let extra = 2 * padding

    nonisolated static func size(cover: CGFloat, round: Bool) -> NSSize {
        NSSize(width: cover + extra, height: cover + extra + 6 + 20 + (round ? 32 : 16))
    }

    var actions: CardActions?
    /// Whether the keyboard reaches it alone, and not through a wall.
    var alone = false
    var selected = false { didSet { if selected != oldValue { needsDisplay = true } } }
    private var row: Row?
    private var context: CardContext?
    private var picture: CGImage?
    private var loading: Task<Void, Never>?
    private var hovered = false { didSet { needsDisplay = true } }

    override var isFlipped: Bool { true }

    func show(_ row: Row?, _ context: CardContext, _ artwork: Artwork) {
        guard row != self.row || context != self.context else { return }
        if source(row, context) != source(self.row, self.context) { load(source(row, context), artwork) }
        (self.row, self.context) = (row, context)
        needsDisplay = true
        setAccessibilityElement(row != nil)
        setAccessibilityRole(.button)
        guard let row else { return setAccessibilityLabel(nil) }
        var said = row.spoken(playing: playing, paused: context.playing.paused, context.words)
        if row.favorite { said += ", " + context.words("Library_FavoriteMark") }
        setAccessibilityLabel(said)
        toolTip = fits(row, context) ? nil : [row.title, row.subtitle].filter { !$0.isEmpty }.joined(separator: "\n")
    }

    private func fits(_ row: Row, _ context: CardContext) -> Bool {
        let room = bounds.width - Self.extra
        return !DrawnLine(row.title, .bodyStrong, .black, within: room).cut && !DrawnLine(row.subtitle, .caption, .black, within: room).cut
    }

    private func source(_ row: Row?, _ context: CardContext?) -> Artwork.Source? {
        guard let row, let context else { return nil }
        if context.round { return row.value.isEmpty ? nil : .artist(row.value) }
        if row.folder { return .folder(row.id) }
        return row.id == 0 ? nil : .album(row.id)
    }

    private func load(_ source: Artwork.Source?, _ artwork: Artwork) {
        loading?.cancel()
        picture = source.flatMap(artwork.last)
        guard let source else { return }
        loading = Task { [weak self] in
            let found = await artwork.image(source)
            guard !Task.isCancelled, let self, found !== picture else { return }
            picture = found
            needsDisplay = true
        }
    }

    private var playing: Bool {
        guard let row, let context, !context.round else { return false }
        return row.folder ? context.playing.folders.contains(row.id) : row.id != 0 && row.id == context.playing.album
    }

    // MARK: Drawing

    override func draw(_: NSRect) {
        guard let context, let drawing = NSGraphicsContext.current?.cgContext else { return }
        let look = context.look
        if hovered || selected {
            look.nsColor(hovered && selected ? .subtleFillColorTertiary : .subtleFillColorSecondary).setFill()
            NSBezierPath(roundedRect: bounds.insetBy(dx: Self.margin, dy: Self.margin), xRadius: 4, yRadius: 4).fill()
        }
        let side = bounds.width - Self.extra
        let cover = CGRect(x: Self.padding, y: Self.padding, width: side, height: side)
        if context.round {
            if let row { Avatar.draw(row.title, picture, in: cover, font: .systemFont(ofSize: 48, weight: .semibold), drawing) }
        } else {
            drawCover(cover, look, drawing)
        }
        if let row {
            let secondary = look.nsColor(.textFillColorSecondary)
            func line(_ text: String, _ style: TextStyle, _ color: NSColor, middle: CGFloat) {
                let line = DrawnLine(text, style, color, within: side)
                line.draw(x: context.round ? cover.midX - line.width / 2 : cover.minX, middle: middle, in: drawing)
            }
            line(row.title, .bodyStrong, look.nsColor(playing ? .accentTextFillColorPrimary : .textFillColorPrimary), middle: cover.maxY + 16)
            line(row.subtitle, .caption, secondary, middle: cover.maxY + 34)
            if context.round { line(row.trailing, .caption, secondary, middle: cover.maxY + 50) }
            if playing { badge(context.playing.paused ? .pause : .speaker2, at: CGPoint(x: cover.minX + 18, y: cover.maxY - 18), look, drawing) }
            if row.favorite { badge(.heartFilled, at: CGPoint(x: cover.maxX - 18, y: cover.maxY - 18), look, drawing) }
        }
        if selected {
            look.nsColor(.accentFillColorDefault).setStroke()
            let frame = NSBezierPath(roundedRect: bounds.insetBy(dx: Self.margin + 1, dy: Self.margin + 1), xRadius: 4, yRadius: 4)
            frame.lineWidth = 2
            frame.stroke()
        }
    }

    private func drawCover(_ rect: CGRect, _ look: Look, _ drawing: CGContext) {
        drawing.saveGState()
        defer { drawing.restoreGState() }
        NSBezierPath(roundedRect: rect, xRadius: Corner.overlay, yRadius: Corner.overlay).addClip()
        if let picture { return picture.fill(rect, drawing) }
        look.nsColor(.controlFillColorSecondary).setFill()
        rect.fill(using: .sourceOver)
        let icon = row?.folder == true ? DrawnLine(.folder, size: 72, look.nsColor(.textFillColorSecondary))
            : DrawnLine(.album, size: 40, look.nsColor(.textFillColorPrimary).withAlphaComponent(0.4))
        icon.draw(x: rect.midX - icon.width / 2, middle: rect.midY, in: drawing)
    }

    private func badge(_ icon: Icon, at center: CGPoint, _ look: Look, _ drawing: CGContext) {
        look.nsColor(.solidBackgroundFillColorTertiary).withAlphaComponent(0.85).setFill()
        NSBezierPath(ovalIn: CGRect(x: center.x - 12, y: center.y - 12, width: 24, height: 24)).fill()
        let line = DrawnLine(icon, size: 14, look.nsColor(.accentTextFillColorPrimary))
        line.draw(x: center.x - line.width / 2, middle: center.y, in: drawing)
    }

    // MARK: The pointer and the keyboard

    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        trackingAreas.forEach(removeTrackingArea)
        addTrackingArea(NSTrackingArea(rect: .zero, options: [.mouseEnteredAndExited, .activeInKeyWindow, .inVisibleRect], owner: self))
        // A card moved or used again gets no exit.
        if hovered, let window { hovered = visibleRect.contains(convert(window.mouseLocationOutsideOfEventStream, from: nil)) }
    }

    override func mouseEntered(with _: NSEvent) { hovered = true }
    override func mouseExited(with _: NSEvent) { hovered = false }

    /// A click with ⌘ or ⇧ selects, which the wall does.
    override func mouseDown(with event: NSEvent) {
        if !alone, !event.modifierFlags.intersection([.command, .shift]).isEmpty { super.mouseDown(with: event) }
    }

    override func mouseUp(with event: NSEvent) {
        guard event.modifierFlags.intersection([.command, .shift]).isEmpty else { return super.mouseUp(with: event) }
        if bounds.contains(convert(event.locationInWindow, from: nil)) { open() }
    }

    override func menu(for _: NSEvent) -> NSMenu? { row.flatMap { actions?.menu($0) } }

    override var acceptsFirstResponder: Bool { alone && NSApp.isFullKeyboardAccessEnabled }
    override var focusRingMaskBounds: NSRect { bounds.insetBy(dx: Self.margin, dy: Self.margin) }
    override func drawFocusRingMask() { NSBezierPath(roundedRect: focusRingMaskBounds, xRadius: 4, yRadius: 4).fill() }

    override func keyDown(with event: NSEvent) {
        if alone, event.specialKey == .carriageReturn || event.keyCode == 49 { open() } else { super.keyDown(with: event) }
    }

    func open() { if let row { actions?.open(row) } }

    override func accessibilityPerformPress() -> Bool {
        open()
        return row != nil
    }

    override func accessibilityPerformShowMenu() -> Bool {
        guard let menu = row.flatMap({ actions?.menu($0) }) else { return false }
        return menu.popUp(positioning: nil, at: NSPoint(x: bounds.midX, y: bounds.midY), in: self)
    }
}

/// A card by itself, in a row of them.
private struct Card: NSViewRepresentable {
    let model: AppModel
    let row: Row
    let round: Bool
    let actions: CardActions

    func makeNSView(context: Context) -> CardView { CardView() }

    func updateNSView(_ view: CardView, context: Context) {
        view.alone = true
        view.actions = actions
        view.show(row, CardContext(model, round: round), model.artwork)
    }
}

/// A title and cards beside each other: scrolled by its arrows, or with `fitted` only as many as the width shows.
struct CardRow: View {
    let model: AppModel
    let title: String
    var style = TextStyle.subtitle
    let cards: [Row]
    var fitted = false
    var viewAll: (() -> Void)?
    @Environment(\.look) private var look
    @State private var width: CGFloat = 0
    @State private var first = 0

    private var actions: CardActions {
        CardActions(open: { model.open(.album($0.id, title: $0.title)) }, menu: { row in
            NSMenu(model.cardMenu(row, RowStore([row]), [0]))
        })
    }

    var body: some View {
        let fit = CoverFit(width: width + 4, extra: 16)
        let side = fitted ? fit.cover : 160
        let size = CardView.size(cover: side, round: false)
        let pitch = fitted ? side + 16 : size.width
        let shown = max(1, fitted ? fit.columns : Int(width / pitch))
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 8) {
                Text(title).font(style.font).accessibilityAddTraits(.isHeader)
                if fitted { Spacer(minLength: 0) }
                if let viewAll { LinkButton(model.words("Home_ViewAll.Content"), viewAll) }
                if !fitted { Spacer(minLength: 0) }
                if !fitted, cards.count > shown {
                    arrow(.chevronLeft, "Search_ScrollBack", to: first - step(shown), first > 0)
                    arrow(.chevronRight, "Search_ScrollForward", to: first + step(shown), first + shown < cards.count)
                }
            }
            ScrollViewReader { reader in
                ScrollView(.horizontal, showsIndicators: false) {
                    LazyHStack(spacing: pitch - size.width) {
                        ForEach(Array((fitted ? cards.prefix(shown) : cards[...]).enumerated()), id: \.offset) { index, row in
                            Card(model: model, row: row, round: false, actions: actions)
                                .frame(width: size.width, height: size.height)
                                .id(index)
                        }
                    }
                }
                .scrollDisabled(fitted)
                .frame(height: size.height)
                // The covers stand under the title, not their cards.
                .padding(.horizontal, -CardView.padding)
                .onChange(of: first) { withAnimation { reader.scrollTo(first, anchor: .leading) } }
            }
        }
        .onGeometryChange(for: CGFloat.self) { $0.size.width } action: { width = $0 }
        .accessibilityElement(children: .contain)
        .accessibilityLabel(title)
    }

    private func step(_ shown: Int) -> Int { max(1, shown * 4 / 5) }

    private func arrow(_ icon: Icon, _ key: String, to: Int, _ enabled: Bool) -> some View {
        let name = model.words(key + ".AutomationProperties.Name")
        return Button { first = min(max(0, to), cards.count - 1) } label: {
            icon.text(size: 12).frame(width: 32, height: 32)
                .foregroundStyle(look.color(enabled ? .textFillColorPrimary : .textFillColorDisabled))
        }
        .buttonStyle(SubtleButtonStyle()).disabled(!enabled).accessibilityLabel(name).help(name)
    }
}

/// A few cards as a wall within something that scrolls.
struct CardGrid: View {
    let model: AppModel
    let cards: [Row]
    let open: (Row) -> Void
    let menu: (Row) -> NSMenu?

    var body: some View {
        Wall {
            ForEach(Array(cards.enumerated()), id: \.offset) { _, row in
                Card(model: model, row: row, round: false, actions: CardActions(open: open, menu: menu))
            }
        }
    }

    private struct Wall: Layout {
        private func fit(_ width: CGFloat?) -> (columns: Int, size: CGSize) {
            let fit = CoverFit(width: width ?? 800, extra: CardView.extra)
            return (fit.columns, CardView.size(cover: fit.cover, round: false))
        }

        func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
            let (columns, size) = fit(proposal.width)
            return CGSize(width: proposal.width ?? 800, height: CGFloat((subviews.count + columns - 1) / columns) * size.height)
        }

        func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
            let (columns, size) = fit(bounds.width)
            for (index, card) in subviews.enumerated() {
                card.place(at: CGPoint(x: bounds.minX + CGFloat(index % columns) * size.width,
                                       y: bounds.minY + CGFloat(index / columns) * size.height), proposal: ProposedViewSize(size))
            }
        }
    }
}

/// A long listing as cards.
struct CoverWall: NSViewRepresentable {
    let model: AppModel
    let rows: RowStore
    let round: Bool
    let name: String
    var reveal = Reveal()
    let open: (Row) -> Void
    let menu: (Row, IndexSet) -> NSMenu?

    func makeCoordinator() -> Coordinator { Coordinator(self) }

    func makeNSView(context: Context) -> NSScrollView {
        let scroll = NSScrollView()
        scroll.documentView = context.coordinator.wall
        scroll.hasVerticalScroller = true
        scroll.scrollerStyle = .overlay
        scroll.drawsBackground = false
        model.position.follow(scroll)
        context.coordinator.watch(scroll)
        context.coordinator.adopt(rows)
        return scroll
    }

    func updateNSView(_ scroll: NSScrollView, context: Context) { context.coordinator.update(self) }

    static func dismantleNSView(_ scroll: NSScrollView, coordinator: Coordinator) { coordinator.rows.arrived = nil }

    @MainActor
    final class Coordinator: NSObject, NSCollectionViewDataSource, NSCollectionViewDelegate {
        private var parent: CoverWall
        private(set) var rows: RowStore
        let wall = Wall()
        private let layout = NSCollectionViewFlowLayout()
        private var context: CardContext
        private var reveal: Reveal
        private var watching: [NSObjectProtocol] = []
        private static let card = NSUserInterfaceItemIdentifier("card")

        init(_ parent: CoverWall) {
            self.parent = parent
            (rows, reveal) = (parent.rows, parent.reveal)
            context = CardContext(parent.model, round: parent.round)
            super.init()
            layout.minimumInteritemSpacing = 0
            layout.minimumLineSpacing = 0
            wall.owner = self
            wall.collectionViewLayout = layout
            wall.backgroundColors = [.clear]
            wall.isSelectable = true
            wall.allowsMultipleSelection = true
            wall.register(CardItem.self, forItemWithIdentifier: Self.card)
            wall.dataSource = self
            wall.delegate = self
        }

        isolated deinit { watching.forEach(NotificationCenter.default.removeObserver) }

        func watch(_ scroll: NSScrollView) {
            func sized(_ view: NSView, _ then: @escaping @MainActor () -> Void) {
                view.postsFrameChangedNotifications = true
                watching.append(NotificationCenter.default.addObserver(forName: NSView.frameDidChangeNotification, object: view, queue: nil) { _ in
                    MainActor.assumeIsolated(then)
                })
            }
            sized(scroll.contentView) { [weak self] in self?.fit() }
            sized(wall) { [weak self] in self?.restore() }
        }

        func adopt(_ rows: RowStore) {
            self.rows.arrived = nil
            self.rows = rows
            rows.arrived = { [weak self] in self?.arrived($0) }
            wall.reloadData()
            restore()
        }

        func update(_ parent: CoverWall) {
            let another = parent.rows !== rows
            self.parent = parent
            wall.setAccessibilityLabel(parent.name)
            let next = CardContext(parent.model, round: parent.round)
            let changed = next != context
            context = next
            if another {
                wall.deselectAll(nil)
                adopt(parent.rows)
                wall.scroll(.zero)
            } else if changed {
                arrived(0..<rows.total)
            }
            fit()
            if parent.reveal != reveal {
                reveal = parent.reveal
                bring(reveal.index)
            }
        }

        private func fit() {
            guard let width = wall.enclosingScrollView?.contentView.bounds.width, width > 0 else { return }
            let cover = CoverFit(width: width, extra: CardView.extra).cover
            let size = CardView.size(cover: cover, round: parent.round)
            if layout.itemSize != size { layout.itemSize = size }
            restore()
        }

        /// After the layout under way, which puts the wall at its top.
        private func restore() {
            guard parent.model.position.restore > 0 else { return }
            Task {
                if rows.loaded, rows.total > 0, layout.itemSize.width > 100, let scroll = wall.enclosingScrollView {
                    parent.model.position.apply(to: scroll)
                }
            }
        }

        private func arrived(_ range: Range<Int>?) {
            guard let range else {
                wall.reloadData()
                return restore()
            }
            for path in wall.indexPathsForVisibleItems() where range.contains(path.item) {
                (wall.item(at: path) as? CardItem)?.card.show(rows[path.item], context, parent.model.artwork)
            }
        }

        private func bring(_ index: Int) {
            guard index < rows.total else { return }
            wall.layoutSubtreeIfNeeded()
            wall.scrollToItems(at: [IndexPath(item: index, section: 0)], scrollPosition: .top)
        }

        func collectionView(_: NSCollectionView, numberOfItemsInSection _: Int) -> Int { rows.total }

        func collectionView(_ wall: NSCollectionView, itemForRepresentedObjectAt path: IndexPath) -> NSCollectionViewItem {
            let item = wall.makeItem(withIdentifier: Self.card, for: path)
            guard let card = (item as? CardItem)?.card else { return item }
            card.actions = CardActions(open: { [weak self] in self?.parent.open($0) }, menu: { [weak self] row in
                guard let self else { return nil }
                let selected = IndexSet(wall.selectionIndexPaths.map(\.item))
                return parent.menu(row, selected.contains(path.item) ? selected : [path.item])
            })
            card.show(rows[path.item], context, parent.model.artwork)
            return item
        }

        func openSelected() { if let first = wall.selectionIndexPaths.min(), let row = rows[first.item] { parent.open(row) } }
    }

    final class Wall: NSCollectionView {
        weak var owner: Coordinator?

        override func keyDown(with event: NSEvent) {
            if event.specialKey == .carriageReturn || event.specialKey == .enter { owner?.openSelected() } else { super.keyDown(with: event) }
        }
    }
}

private final class CardItem: NSCollectionViewItem {
    let card = CardView()
    override func loadView() { view = card }
    override var isSelected: Bool { didSet { card.selected = isSelected } }
}

/// The initials beside a list in a name order, each bringing its first name to the top. A bar too low for all of them
/// shows letters spread evenly with "•" for those between.
struct JumpBar: View {
    let model: AppModel
    let offsets: [String: Int]
    let jump: (Int) -> Void
    @Environment(\.look) private var look

    struct Slot: Equatable { let labels: ArraySlice<String> }

    nonisolated static func slots(_ labels: [String], height: CGFloat) -> [Slot] {
        var slots = min(labels.count, max(3, Int(height / 18)))
        if slots == labels.count { return labels.indices.map { Slot(labels: labels[$0...$0]) } }
        if slots % 2 == 0 { slots -= 1 }
        let letters = slots / 2 + 1
        var out: [Slot] = [], previous = 0
        for i in 0..<letters {
            let shown = (i * (labels.count - 1) + (letters - 1) / 2) / (letters - 1)
            if i > 0 { out.append(Slot(labels: labels[previous + 1..<shown])) }
            out.append(Slot(labels: labels[shown...shown]))
            previous = shown
        }
        return out
    }

    private static let labels = Bridge.initialLabels().map { String($0) }

    var body: some View {
        GeometryReader { room in
            VStack(spacing: 0) {
                ForEach(Array(Self.slots(Self.labels, height: room.size.height).enumerated()), id: \.offset) { _, slot in
                    let offset = slot.labels.lazy.compactMap { offsets[$0] }.first
                    let dot = slot.labels.count > 1
                    let name = dot ? "\(slot.labels.first!)–\(slot.labels.last!)" : slot.labels.first ?? ""
                    Button { if let offset { jump(offset) } } label: {
                        Text(dot ? "•" : name).font(TextStyle.caption.font)
                            .foregroundStyle(look.color(offset == nil ? .textFillColorDisabled : .textFillColorPrimary))
                            .frame(maxWidth: .infinity, maxHeight: .infinity)
                    }
                    .buttonStyle(SubtleButtonStyle())
                    .disabled(offset == nil)
                    .accessibilityLabel(name)
                    .help(dot ? name : "")
                }
            }
        }
        .frame(width: 28)
    }
}
