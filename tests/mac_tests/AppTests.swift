// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import Network
import SwiftUI
import XCTest

@MainActor
final class AppTests: XCTestCase {
    private var folder = URL(fileURLWithPath: "/")

    override func setUp() async throws {
        folder = FileManager.default.temporaryDirectory.appending(path: "camel-app-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: folder.appending(path: "music"), withIntermediateDirectories: true)
        setenv("CAMELPLAYER_DATA", folder.path, 1)
    }

    override func tearDown() async throws {
        unsetenv("CAMELPLAYER_DATA")
        UserDefaults.standard.removeObject(forKey: "AppleLanguages")
        try FileManager.default.removeItem(at: folder)
    }

    func testBackReturnsToThePagesCovered() {
        var trail = Trail()
        trail.choose(.tag(.albums))
        trail.open(.album(1, title: "One"), leaving: 300)
        trail.open(.album(1, title: "One"), leaving: 5)
        trail.open(.search("two"), leaving: 20)
        XCTAssertNil(trail.selected)
        XCTAssertEqual(trail.goBack(), 20)
        XCTAssertEqual(trail.page, .album(1, title: "One"))
        XCTAssertEqual(trail.goBack(), 300, "where the list was scrolled")
        XCTAssertEqual(trail.selected, .albums)
        XCTAssertFalse(trail.canGoBack)
        trail.open(.person(Person(name: "Three")))
        trail.choose(.tag(.home))
        XCTAssertFalse(trail.canGoBack, "choosing a page starts afresh")
    }

    func testThePagesOfAnAlbumThatIsNoMoreAreLeft() {
        var trail = Trail()
        trail.choose(.album(1, title: "One"))
        trail.open(.album(2, title: "Two"))
        trail.open(.search("three"))
        XCTAssertEqual(trail.albums, [1, 2])
        trail.forget([2])
        XCTAssertEqual(trail.page, .search("three"))
        trail.goBack()
        XCTAssertEqual(trail.page, .album(1, title: "One"))
        trail.forget([1])
        XCTAssertEqual(trail.page, .tag(.albums))
        XCTAssertFalse(trail.canGoBack)
    }

    func testARowIsReadOutWithItsAlbumAndLength() {
        XCTAssertEqual(Row(title: "One", subtitle: "Two", detail: "Three", trailing: "3:20").spoken(playing: false, paused: false, Words(language: "en")),
                       "One, Two, Three, 3:20")
    }

    func testThePlayButtonNamesAPlayersOwnReason() {
        var playback = Server.PlaybackSnapshot()
        playback.error = .init(.DeviceInUse)
        let words = Words(language: "en")
        XCTAssertEqual(PlayState(playback, .Network, words).tip, words("Error_PlayerInUse"))
        XCTAssertEqual(PlayState(playback, .CoreAudio, words).tip, words("Error_DeviceInUse"))
    }

    func testAGroupsLostMemberIsToldWithItsOwnReason() {
        var member = Server.GroupMemberState(), zone = Server.ZoneSnapshot()
        member.lost = .init(.DeviceInUse)
        zone.backend = .Network
        zone.playback.members.push_back(member)
        let words = Words(language: "en")
        XCTAssertEqual(Zones(Server.Snapshot(), words).detail(zone), words("Zone_MemberLost", "", words("Error_PlayerInUse")))
    }

    func testEscapeCancelsAQuestionWhoseReturnDoesToo() async {
        _ = NSApplication.shared
        var taken = false
        let press = Timer(timeInterval: 0.2, repeats: false) { _ in
            MainActor.assumeIsolated {
                let escape = NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: [], timestamp: 0, windowNumber: 0, context: nil,
                                              characters: "\u{1b}", charactersIgnoringModifiers: "\u{1b}", isARepeat: false, keyCode: 53)!
                taken = NSApp.modalWindow?.performKeyEquivalent(with: escape) == true
                if !taken { NSApp.abortModal() }
            }
        }
        RunLoop.main.add(press, forMode: .modalPanel)
        let yes = await Dialog.ask("Delete?", primary: "Delete", cancel: "取消", safe: true)
        XCTAssertTrue(taken)
        XCTAssertFalse(yes)
    }

    func testQuittingIsNotHeldBackByASheet() async {
        final class Asked: NSObject, NSApplicationDelegate {
            let asked: XCTestExpectation
            init(_ asked: XCTestExpectation) { self.asked = asked }
            func applicationShouldTerminate(_: NSApplication) -> NSApplication.TerminateReply {
                asked.fulfill()
                return .terminateCancel
            }
        }
        let app = NSApplication.shared, before = app.delegate, delegate = Asked(expectation(description: "asked to quit"))
        app.delegate = delegate
        let window = NSWindow(contentViewController: NSHostingController(
            rootView: Color.clear.frame(width: 300, height: 200).sheet(isPresented: .constant(true)) { Text("Stopped").padding() }))
        window.isReleasedWhenClosed = false
        window.orderBack(nil)
        for _ in 0..<100 where window.attachedSheet == nil { try? await Task.sleep(for: .milliseconds(20)) }
        XCTAssertNotNil(window.attachedSheet)
        AppModel().quit()
        await fulfillment(of: [delegate.asked], timeout: 5)
        app.delegate = before
        window.attachedSheet.map(window.endSheet)
        window.close()
    }

    func testARowsMarksSayWhatTheyMean() {
        let model = AppModel(), look = Look(theme: .light, accent: Look.systemAccent), words = model.words
        func tips(_ style: RowStyle, _ change: (inout Row) -> Void) -> [String] {
            var row = Row(title: "One")
            change(&row)
            let view = RowView(frame: NSRect(x: 0, y: 0, width: 900, height: 40))
            view.show(row, RowContext(model: model, look: look, style: style))
            return view.tips
        }
        XCTAssertEqual(tips(.queue) { $0.automatic = true }, [words("Queue_AutomaticIcon.ToolTipService.ToolTip")])
        XCTAssertEqual(tips(.entries) { $0.unavailable = true }, [words("Playlist_UnavailableIcon.ToolTipService.ToolTip")])
        XCTAssertEqual(tips(.played) { $0.unavailable = true }, [words("Home_UnavailableIcon.ToolTipService.ToolTip")])
        XCTAssertEqual(tips(.entries) { _ in }, [])
    }

    func testAButtonsTooltipIsAppKits() {
        func tips(_ view: NSView) -> [String] { [view.toolTip].compactMap { $0 } + view.subviews.flatMap(tips) }
        func shown(_ text: String) -> [String] {
            let host = NSHostingView(rootView: Button("Play") {}.help(text))
            host.frame = NSRect(x: 0, y: 0, width: 100, height: 40)
            host.layoutSubtreeIfNeeded()
            return tips(host)
        }
        XCTAssertEqual(shown("Plays the album"), ["Plays the album"])
        XCTAssertEqual(shown(""), [])
    }

    func testANumberFieldKeepsItsNameOnceItHoldsAValue() {
        func speak(_ on: Bool) {
            NSApplication.shared.perform(NSSelectorFromString("accessibilitySetValue:forAttribute:"), with: on, with: "AXEnhancedUserInterface")
        }
        speak(true)
        defer { speak(false) }
        func names(_ element: Any) -> [String?] {
            guard let element = element as? NSAccessibilityProtocol else { return [] }
            let own = element.accessibilityRole() == .textField ? [element.accessibilityLabel()] : []
            return own + (element.accessibilityChildren() ?? []).flatMap(names)
        }
        let host = NSHostingView(rootView: NumberField(name: "Preamp", value: .constant(3), range: 0...6))
        host.frame = NSRect(x: 0, y: 0, width: 300, height: 100)
        host.layoutSubtreeIfNeeded()
        RunLoop.main.run(until: .now + 0.3)
        XCTAssertEqual(names(host), ["Preamp"])
    }

    private func shownWindow(_ content: some View, height: CGFloat) -> NSWindow {
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 860, height: height), styleMask: [.titled], backing: .buffered, defer: false)
        window.isReleasedWhenClosed = false
        window.contentView = NSHostingView(rootView: content)
        window.contentView?.layoutSubtreeIfNeeded()
        RunLoop.main.run(until: .now + 0.3)
        return window
    }

    private func turnFullKeyboardAccessOn() {
        let given = UserDefaults.standard.volatileDomain(forName: UserDefaults.argumentDomain)
        UserDefaults.standard.setVolatileDomain(given.merging(["AppleKeyboardUIMode": 2]) { $1 }, forName: UserDefaults.argumentDomain)
        addTeardownBlock { @MainActor in UserDefaults.standard.setVolatileDomain(given, forName: UserDefaults.argumentDomain) }
    }

    private func descendants(_ view: NSView) -> [NSView] { [view] + view.subviews.flatMap(descendants) }

    func testAControlReachedByTabIsScrolledIntoView() throws {
        let window = shownWindow(ScrollView {
            VStack { ForEach(0..<20, id: \.self) { _ in TextField("Host", text: .constant("")).frame(height: 40) } }
        }, height: 200)
        defer { window.close() }
        func height(_ view: NSView) -> CGFloat { view.convert(view.bounds, to: nil).minY }
        let last = try XCTUnwrap(descendants(window.contentView!).compactMap { $0 as? NSTextField }.min { height($0) < height($1) })
        let scroll = try XCTUnwrap(last.enclosingScrollView)
        XCTAssertFalse(scroll.documentVisibleRect.intersects(last.convert(last.bounds, to: scroll.documentView)))
        XCTAssertTrue(window.makeFirstResponder(last))
        WindowKeys.showFocus(in: window)
        XCTAssertTrue(scroll.documentVisibleRect.contains(last.convert(last.bounds, to: scroll.documentView)))
    }

    func testACardInARowBelowTheEdgeIsScrolledIntoView() throws {
        let row = CardRow(model: AppModel(), title: "Albums", cards: [Row(title: "One"), Row(title: "Two")])
        let window = shownWindow(ScrollView { VStack { Color.clear.frame(height: 400); row }.padding(20) }, height: 300)
        defer { window.close() }
        let card = try XCTUnwrap(descendants(window.contentView!).compactMap { $0 as? CardView }.first)
        func shown() -> Bool { window.contentLayoutRect.contains(card.convert(card.bounds, to: nil)) }
        XCTAssertFalse(shown())
        XCTAssertTrue(window.makeFirstResponder(card))
        WindowKeys.showFocus(in: window)
        XCTAssertTrue(shown())
    }

    func testACoverWallReachedByTabHasACoverChosen() throws {
        turnFullKeyboardAccessOn()
        let rows = RowStore([Row(title: "One"), Row(title: "Two"), Row(title: "Three")])
        let albums = CoverWall(model: AppModel(), rows: rows, round: false, name: "Albums", open: { _ in }, menu: { _, _ in nil })
        let window = shownWindow(albums, height: 150)
        defer { window.close() }
        let wall = try XCTUnwrap(descendants(window.contentView!).compactMap { $0 as? CoverWall.Wall }.first)
        XCTAssertEqual(wall.enclosingScrollView?.verticalScroller?.acceptsFirstResponder, false)
        XCTAssertTrue(window.makeFirstResponder(wall))
        WindowKeys.showFocus(in: window)
        XCTAssertEqual(wall.selectionIndexPaths.map(\.item), [0])
        let right = String(UnicodeScalar(NSRightArrowFunctionKey)!)
        wall.keyDown(with: try XCTUnwrap(NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: [.numericPad, .function], timestamp: 0,
                                                          windowNumber: window.windowNumber, context: nil, characters: right,
                                                          charactersIgnoringModifiers: right, isARepeat: false, keyCode: 124)))
        XCTAssertEqual(wall.selectionIndexPaths.map(\.item), [1])
        WindowKeys.showFocus(in: window)
        XCTAssertEqual(wall.selectionIndexPaths.map(\.item), [1])
    }

    func testOutputsAreDrawnAgainWhenOneIsRenamed() async throws {
        let model = AppModel()
        await model.open()
        model.guideShown = false
        model.settingsAsked = .outputs
        let window = shownWindow(SettingsView(model: model), height: 700)
        try await Task.sleep(for: .milliseconds(500))
        for turn in 0..<20 {
            let rows = Zones(model.outputsShown, model.words).outputs
            let row = try XCTUnwrap(rows.isEmpty ? nil : rows[turn % rows.count])
            model.change { $0 = Bridge.withOutputName($0, row, std.string("An output with a long name, \(turn)"), model.devices) }
            window.contentView?.layoutSubtreeIfNeeded()
            try await Task.sleep(for: .milliseconds(10))
        }
        window.close()
        await model.close()
    }

    func testTabGoesThroughTheSidebarThenThePageThenTheBar() async {
        turnFullKeyboardAccessOn()
        let model = AppModel()
        await model.open()
        model.guideShown = false
        model.choose(.tag(.tracks))
        let window = shownWindow(MainView(model: model), height: 632)
        window.orderBack(nil)
        try? await Task.sleep(for: .milliseconds(500))
        var parts: [String] = []
        for _ in 0..<60 {
            if let field = (window.firstResponder as? NSTextView)?.delegate as? NSView {
                window.selectKeyView(following: field)
            } else {
                window.selectNextKeyView(nil)
            }
            guard let view = window.firstResponder as? NSView else { break }
            let place = view.convert(view.bounds, to: nil), top = window.contentLayoutRect.maxY - place.midY
            let part = top < 48 ? "title" : place.midY < 110 ? "bar" : place.midX < 216 ? "sidebar" : "page"
            if parts.last != part { parts.append(part) }
        }
        window.close()
        await model.close()
        XCTAssertEqual(Array(parts.prefix(4)), ["title", "sidebar", "page", "bar"])
    }

    func testThePlayedListsColumnsAreNamedAfterWhatTheyShow() {
        for (language, date, heard, plays) in [("en", "Date played", "Listened", "Plays"), ("zh-Hant", "播放日期", "聆聽時間", "播放次數")] {
            let words = Words(language: language)
            func names(_ list: PlayedList, _ byTime: Bool) -> [String] { list.columns(byTime: byTime).suffix(2).map { words($0) } }
            XCTAssertEqual(names(.history, false), [date, heard])
            XCTAssertEqual(names(.topTracks, false), [words("Library_SortAlbum"), plays])
            XCTAssertEqual(names(.topTracks, true), [words("Library_SortAlbum"), heard])
        }
    }

    func testARowsTimeAndAvatar() {
        XCTAssertEqual(clock(0), "0:00")
        XCTAssertEqual(clock(754_900), "12:34")
        XCTAssertEqual(clock(3_723_000), "1:02:03")
        XCTAssertEqual(Avatar.initial("“abba”"), "A")
        XCTAssertEqual(Avatar.initial("…"), "")
    }

    func testCoversStayCloseTo160PointsWide() {
        for width in stride(from: CGFloat(160), through: 2400, by: 37) {
            let fit = CoverFit(width: width, extra: CardView.extra)
            XCTAssertGreaterThanOrEqual(fit.cover, 140)
            if fit.columns > 1 { XCTAssertLessThanOrEqual(CGFloat(fit.columns) * (fit.cover + CardView.extra), width) }
        }
    }

    func testALowJumpBarKeepsItsEndsAndEveryInitial() {
        let labels = (0..<29).map(String.init)
        XCTAssertEqual(JumpBar.slots(labels, height: 1000).map(\.labels.count), Array(repeating: 1, count: 29))
        let low = JumpBar.slots(labels, height: 200)
        XCTAssertEqual(low.count, 11)
        XCTAssertEqual(low.flatMap(\.labels), labels)
        XCTAssertEqual([low.first?.labels.count, low.last?.labels.count], [1, 1])
    }

    func testAColumnBoundaryMovesItsTwoColumnsOnly() {
        XCTAssertEqual(Columns.moved([300, 200, 200], 0, by: -50), Columns(title: 250, artist: 250, album: 200))
        XCTAssertEqual(Columns.moved([300, 200, 200], 1, by: 500), Columns(title: 300, artist: 320, album: 80))
        XCTAssertNil(Columns.moved([80, 70, 200], 0, by: 5))
    }

    func testMovingAPlaylistsEntries() {
        func moved(_ indexes: IndexSet, _ target: Int) -> [Int] { PlaylistStore.moved([0, 1, 2, 3, 4], indexes, to: target).0 }
        XCTAssertEqual(moved([0], 3), [1, 2, 0, 3, 4])
        XCTAssertEqual(moved([1, 4], 0), [1, 4, 0, 2, 3])
        XCTAssertEqual(PlaylistStore.moved([0, 1, 2, 3, 4], [0, 1], to: 5).1, 3)
        XCTAssertEqual(steppedTarget([1, 2], 1, of: 5).map { moved([1, 2], $0) }, [0, 3, 1, 2, 4])
        XCTAssertEqual(steppedTarget([1, 2], -1, of: 5).map { moved([1, 2], $0) }, [1, 2, 0, 3, 4])
        XCTAssertNil(steppedTarget([0, 1], -1, of: 5))
        XCTAssertNil(steppedTarget([4], 1, of: 5))
    }

    func testAHeartShowsBeforeThePageIsReadAgain() {
        let rows = RowStore([Row(file: 1), Row(file: 2)])
        rows.mark([2], favorite: true)
        XCTAssertEqual([rows[0]?.favorite, rows[1]?.favorite], [false, true])
        XCTAssertNil(rows[2])
    }

    func testAHeartGivesWayToWhatIsReadLater() {
        let rows = RowStore([Row(file: 1)])
        rows.mark([1], favorite: true)
        XCTAssertEqual(rows.all, [Row(file: 1, favorite: true)])
        rows.all = [Row(file: 1)]
        XCTAssertEqual(rows[0]?.favorite, false)
    }

    func testAnActionIsForTheRowsShownWhenItWasOffered() async throws {
        actor Library {
            var revision: UInt64 = 1, first: Int64 = 0
            func change(_ revision: UInt64) { (self.revision, first) = (revision, first - 1) }
            func page(_ offset: Int, _ limit: Int) -> RowPage<Row> {
                RowPage(revision: revision, total: 300,
                        rows: (offset..<min(300, offset + limit)).map { Row(id: Int64($0) + first, file: Int64($0) + first + 10) })
            }
        }
        let library = Library(), rows = RowStore { offset, limit, _ in await library.page(offset, limit) }
        rows.refresh()
        try await eventually("the first page") { rows.loaded }
        await library.change(1)
        let shown = try await Selection(store: rows, indexes: [3]).rows()
        XCTAssertEqual(shown.map(\.id), [3])

        let offered = Selection(store: rows, indexes: [3, 4])
        await library.change(2)
        rows.refresh()
        try await eventually("the new revision") { rows[3]?.id == 1 }
        let acted = try await offered.rows()
        XCTAssertEqual(acted.map(\.id), [3, 4])
    }

    func testAFilesNameInAWindowsPath() {
        XCTAssertEqual(fileTitle("/Music/A/01 x.flac"), "01 x")
        XCTAssertEqual(fileTitle("C:\\Music\\A\\01 x.flac"), "01 x")
        XCTAssertEqual(fileTitle("\\\\NAS\\Music\\01 x.flac"), "01 x")
        XCTAssertEqual(fileTitle("/Music/AC\\DC.flac"), "AC\\DC")
        XCTAssertEqual(fileTitle("AC\\DC.flac"), "AC\\DC")
    }

    func testAPlaylistShortenedElsewhereKeepsAnEntrysMenuToIt() async throws {
        let model = AppModel()
        await model.open()
        let link = try XCTUnwrap(model.link)
        for name in ["one", "two", "three"] { FileManager.default.createFile(atPath: folder.appending(path: name + ".flac").path, contents: Data()) }
        let list = folder.appending(path: "list.m3u8")
        try Data("one.flac\ntwo.flac\nthree.flac\n".utf8).write(to: list)
        let id = try await link.read { bridge, _ in bridge.importPlaylist(std.string(list.path)) }.playlist
        let store = PlaylistStore(id, link, model.words), other = PlaylistStore(id, link, model.words)
        await store.read()
        await other.read()
        XCTAssertEqual(store.rows.total, 3)
        let last = store.ids([2]), gone = store.ids([0])
        other.remove([0])
        try await eventually("the playlist without its first entry") { other.rows.total == 2 }
        for _ in 0..<100 where store.rows.total == 3 {
            await store.read()
            try await Task.sleep(for: .milliseconds(20))
        }
        XCTAssertEqual(store.rows.total, 2)
        XCTAssertEqual(store.places(last), [1])
        XCTAssertEqual(store.places(gone), [])
        store.remove(store.places(gone))
        XCTAssertEqual(store.rows.total, 2)
        store.remove(store.places(last))
        XCTAssertEqual(store.rows.all.map(\.title), ["two"])
        await store.read()
        await model.close()
    }

    func testEveryPageHasItsNameInBothLanguages() {
        for words in [Words(language: "en"), Words(language: "zh-Hant")] {
            for tag in PageTag.allCases { XCTAssertNotEqual(words(tag.title), tag.title) }
        }
    }

    func testAMonthIsNamedInTheAppsLanguageAndLeadsBackToTheMonths() {
        var month = Server.PlayedMonth()
        (month.start, month.tracks) = ("2026-11-01", 1)
        for album in 1...5 { month.covers.push_back(Int64(album)) }
        let row = Words(language: "en").row(month)
        XCTAssertEqual([row.title, row.subtitle, row.value], ["November 2026", "1 track", "2026-11-01"])
        XCTAssertTrue(row.month)
        XCTAssertEqual(row.covers, [1, 2, 3, 4, 5])
        XCTAssertEqual(Words(language: "zh-Hant").month("2026-11-01"), "2026年11月")
        var trail = Trail()
        trail.open(.month(row.value))
        XCTAssertEqual(trail.selected, .monthly)
    }

    func testTheNotesOfAReleaseShowNoMarkdown() throws {
        let words = Words(language: "zh-Hant")
        let notes = releaseNotes("0.6.4\n\nAdded:\n\n- **Mono:** see `library.db`\r\n- Two", "0.6.4", words)
        XCTAssertEqual(notes.string, words("Update_NotesLink") + "\n\n0.6.4\n\nAdded:\n\n•\tMono: see library.db\n•\tTwo")
        func traits(_ part: String) throws -> NSFontDescriptor.SymbolicTraits {
            let at = (notes.string as NSString).range(of: part).location
            return try XCTUnwrap(notes.attribute(.font, at: at, effectiveRange: nil) as? NSFont).fontDescriptor.symbolicTraits
        }
        XCTAssertTrue(try traits("Mono:").contains(.bold))
        XCTAssertTrue(try traits("0.6.4").contains(.bold))
        XCTAssertFalse(try traits("see").contains(.bold))
        XCTAssertTrue(try traits("library.db").contains(.monoSpace))
        XCTAssertEqual(notes.attribute(.link, at: 0, effectiveRange: nil) as? URL,
                       URL(string: "https://github.com/pcjustin/CamelPlayer/releases/tag/v0.6.4"))

        let changelog = try String(contentsOf: URL(filePath: #filePath).appending(path: "../../../CHANGELOG.md").standardized, encoding: .utf8)
        let whole = releaseNotes(changelog, "0.6.4", words).string
        for mark in ["**", "`", "\n- ", "\n#"] { XCTAssertFalse(whole.contains(mark), mark) }
    }

    func testSpaceAndTheArrowsGoToATextBeingEdited() throws {
        func key(_ code: UInt16, _ text: String, _ modifiers: NSEvent.ModifierFlags = []) throws -> NSEvent {
            try XCTUnwrap(NSEvent.keyEvent(
                with: .keyDown, location: .zero, modifierFlags: modifiers, timestamp: 0, windowNumber: 0, context: nil,
                characters: text, charactersIgnoringModifiers: text, isARepeat: false, keyCode: code))
        }
        let space = try key(49, " "), right = try key(124, "\u{F703}", [.command, .function, .numericPad])
        XCTAssertEqual(WindowKey.of(space, editing: false, controlFocused: false), .playPause)
        XCTAssertEqual(WindowKey.of(space, editing: true, controlFocused: false), .pass)
        XCTAssertEqual(WindowKey.of(space, editing: false, controlFocused: true), .pass)
        XCTAssertEqual(WindowKey.of(try key(53, "\u{1B}"), editing: false, controlFocused: true), .escape)
        XCTAssertEqual(WindowKey.of(try key(53, "\u{1B}"), editing: true, controlFocused: false), .pass, "the search field has it")
        XCTAssertEqual(WindowKey.of(right, editing: true, controlFocused: false), .toText)
        XCTAssertEqual(WindowKey.of(right, editing: false, controlFocused: false), .pass, "the menu has it")
    }

    func testTheGuideShowsOnceAndTheSettingsChosenAreKept() async throws {
        let first = AppModel()
        await first.open()
        XCTAssertEqual(first.opening, .open)
        XCTAssertTrue(first.guideShown)
        await first.addFolders([folder.appending(path: "music").path])
        XCTAssertEqual(first.roots.map { String($0.name) }, ["music"])
        first.change {
            $0.theme = .Black
            $0.language = "en-US"
            $0.firstRunDone = true
        }
        XCTAssertEqual(first.look.theme, .black)
        XCTAssertEqual(first.words("Nav_Home.Content"), "Home")
        await first.close()

        let second = AppModel()
        await second.open()
        XCTAssertFalse(second.guideShown)
        XCTAssertEqual(second.look.theme, .black)
        XCTAssertEqual(second.words.language, "en")
        await second.close()
    }

    func testWhyAnUpdateDidNotComeStaysUntilItIsClosed() async throws {
        let assets = ["", "-SHA256SUMS"].map { sums in
            #"{"name":"CamelPlayer-9.9.9-macos-arm64\#(sums.isEmpty ? ".dmg" : sums + ".txt")","browser_download_url":"http://127.0.0.1:1/"}"#
        }
        let release = #"{"tag_name":"v9.9.9","body":"","assets":[\#(assets.joined(separator: ","))]}"#
        let options = NWParameters.tcp
        options.requiredLocalEndpoint = .hostPort(host: "127.0.0.1", port: .any)
        let feed = try NWListener(using: options)
        feed.newConnectionHandler = { connection in
            connection.start(queue: .global())
            connection.receive(minimumIncompleteLength: 1, maximumLength: 65536) { _, _, _, _ in
                let answer = "HTTP/1.1 200 OK\r\nContent-Length: \(release.utf8.count)\r\nConnection: close\r\n\r\n" + release
                connection.send(content: Data(answer.utf8), completion: .contentProcessed { _ in connection.cancel() })
            }
        }
        feed.start(queue: .global())
        defer { feed.cancel() }
        while (feed.port?.rawValue ?? 0) == 0 { try await Task.sleep(for: .milliseconds(10)) }
        setenv("CAMELPLAYER_UPDATE_URL", "http://127.0.0.1:\(feed.port!.rawValue)", 1)
        defer { unsetenv("CAMELPLAYER_UPDATE_URL") }

        for (result, title) in [("cancelled", "Update_CancelledTitle"), ("undone", "Update_FailedTitle")] {
            try Data("\(result) 9.9.9".utf8).write(to: folder.appending(path: "update-result"))
            let model = AppModel()
            await model.open()
            let reason = model.words(title, "9.9.9"), offer = model.words("Update_AvailableTitle", "9.9.9")
            XCTAssertEqual(model.updates.line?.title, reason)
            await model.updates.check(asked: false)
            XCTAssertEqual(model.updates.line?.title, reason)
            model.updates.close()
            XCTAssertEqual(model.updates.line?.title, offer)
            model.updates.close()
            XCTAssertNil(model.updates.line)
            await model.close()
        }

        try Data("cancelled 9.9.9".utf8).write(to: folder.appending(path: "update-result"))
        let model = AppModel()
        await model.open()
        await model.updates.check(asked: true)
        XCTAssertEqual(model.updates.line?.title, model.words("Update_AvailableTitle", "9.9.9"))
        await model.close()
    }

    func testDeletingAnOutputSaysThatItPlays() {
        let model = AppModel(), words = model.words
        var zone = Server.ZoneSnapshot()
        XCTAssertEqual(model.deleteText(nil), words("Output_DeleteText"))
        zone.playback.state = .Paused
        XCTAssertEqual(model.deleteText(zone), words("Output_DeleteText"))
        zone.playback.state = .Playing
        XCTAssertEqual(model.deleteText(zone), words("Output_DeletePlaying") + "\n" + words("Output_DeleteText"))
        var entries = zone.queue.entries.__getUnsafe().pointee
        entries.push_back(Server.QueueEntry(id: 7, source: .init("/music/one.flac", .init()), title: "One", artist: "", album: "",
                                            albumId: 0, automatic: false, file: 0, favorite: false))
        zone.queue.entries = .init(entries)
        XCTAssertEqual(model.deleteText(zone), words("Output_DeletePlaying") + "\n" + words("Output_DeleteQueueText"))
    }

    private func told(run: UInt64, _ ids: [UInt64], current: UInt64) -> Server.Snapshot {
        var told = Server.Snapshot(), entries = told.queue.entries.__getUnsafe().pointee
        for id in ids {
            entries.push_back(Server.QueueEntry(id: id, source: .init(std.string("/music/\(id).flac"), .init()), title: "", artist: "",
                                                album: "", albumId: 0, automatic: false, file: 0, favorite: false))
        }
        told.queue.entries = .init(entries)
        (told.run, told.selectedZone, told.queue.revision, told.queueEntryId) = (run, "a", 2, current)
        return told
    }

    func testAServerStartedAgainGivesItsOwnQueue() {
        let queue = PlayQueue()
        queue.take(told(run: 1, Array(1...12), current: 1))
        queue.take(told(run: 2, Array(21...30), current: 21))
        XCTAssertEqual(queue.ids, Array(21...30))
        XCTAssertEqual(queue.rows.total, 10)
        queue.take(told(run: 3, Array(31...40), current: 21))
        XCTAssertEqual(queue.ids, Array(31...40))
    }

    func testAnErrorOfAServerStartedAgainIsTold() {
        let model = AppModel()
        var told = Server.Snapshot()
        (told.run, told.playback.revision) = (1, 1)
        model.alerts.take(told, model.words)
        XCTAssertNil(model.alerts.error)
        (told.run, told.playback.error) = (2, .init(.FileOpen))
        model.alerts.take(told, model.words)
        XCTAssertNotNil(model.alerts.error)
    }

    func testAReceiverThatLeavesAServerStartedAgainIsTold() {
        let model = AppModel()
        var told = Server.Snapshot(), gone = Server.ReceiverLeft()
        (gone.serial, gone.name) = (1, "Kitchen")
        (told.run, told.playback.receiverLeft) = (1, .init(gone))
        model.alerts.take(told, model.words)
        XCTAssertNotNil(model.alerts.receiver)
        model.alerts.close()
        (told.run, told.playback.receiverLeft) = (2, .init())
        model.alerts.take(told, model.words)
        XCTAssertNil(model.alerts.receiver)
        told.playback.receiverLeft = .init(gone)
        model.alerts.take(told, model.words)
        XCTAssertNotNil(model.alerts.receiver)
    }

    func testAFolderThatCouldNotBeReadIsReadAgain() async throws {
        let model = AppModel(), tree = FolderTree(data: folder.path)
        await model.open()
        await tree.read(model)
        await model.close()
        tree.rows.all = [Row(id: 1, folder: true)]
        tree.toggle(0, model)
        try await Task.sleep(for: .milliseconds(100))
        XCTAssertEqual(tree.rows.all.map(\.expanded), [true])
        await model.open()
        await tree.read(model)
        XCTAssertTrue(tree.rows.all.isEmpty)
        await model.close()
    }

    func testAMergeThatFailsOpensNothing() async throws {
        let model = AppModel()
        await model.open()
        model.choose(.tag(.albums))
        model.open(.album(1, title: "One"))
        await model.merge([1], into: 2, title: "Two")
        XCTAssertEqual(model.trail.page, .album(1, title: "One"))
        XCTAssertEqual(model.notice?.title, model.words("Library_ChangeFailed"))
        XCTAssertNotEqual(model.notice?.title, "Library_ChangeFailed")
        XCTAssertEqual(model.notice?.message.isEmpty, false)
        await model.close()
    }

    func testAPairingAwaitedLeavesNoOtherChoice() async throws {
        let silent = try NWListener(using: .tcp, on: .any)
        silent.newConnectionHandler = { $0.start(queue: .main) }
        silent.start(queue: .main)
        defer { silent.cancel() }
        for _ in 0..<50 where silent.port?.rawValue ?? 0 == 0 { try await Task.sleep(for: .milliseconds(20)) }
        var found = Server.FoundServer()
        (found.address, found.announced.port) = ("127.0.0.1", try XCTUnwrap(silent.port?.rawValue))
        let model = AppModel()
        model.fail(.unreached)
        let pairing = Task { await model.startOver(found) }
        for _ in 0..<50 where model.opening != .waiting { try await Task.sleep(for: .milliseconds(20)) }
        XCTAssertEqual(model.opening, .waiting)
        await pairing.value
        XCTAssertEqual(model.opening, .failed(.unreached))
    }

    func testAnotherDevicesPauseIsToldUntilTheMusicPlaysAgain() {
        let model = AppModel()
        var zone = Server.ZoneSnapshot(), told = Server.Snapshot()
        (zone.id, told.selectedZone) = ("a", "a")
        func take() {
            told.zones = .init([zone])
            model.computers.take(told)
        }
        zone.playback.state = .Playing
        take()
        (zone.change.serial, zone.change.device, zone.change.name, zone.change.kind) = (1, "phone", "Phone", "paused")
        zone.playback.state = .Paused
        take()
        XCTAssertEqual(model.computers.said, model.words("Change_paused", "Phone", ""))
        zone.playback.state = .Playing
        take()
        XCTAssertNil(model.computers.said)
    }

    func testTheDailyCheckEndsWithItsWindow() async throws {
        weak var updates: Updates?
        do {
            let model = AppModel()
            await model.open()
            updates = model.updates
            await model.close()
        }
        for _ in 0..<50 where updates != nil { try await Task.sleep(for: .milliseconds(100)) }
        XCTAssertNil(updates)
    }

    func testANoticeOpenAsTheLanguageChangesIsClosedAndAStandingErrorToldAnew() {
        let model = AppModel()
        var told = Server.Snapshot()
        (told.playback.revision, told.playback.error) = (1, .init(.FileOpen))
        model.alerts.take(told, model.words)
        model.computers.said = "Paused by Phone."
        let before = model.alerts.error?.title
        model.change { $0.language = Bundle(for: AppModel.self).preferredLocalizations.first == "en" ? "zh-TW" : "en-US" }
        XCTAssertNil(model.computers.said)
        XCTAssertNil(model.alerts.error)
        model.alerts.take(told, model.words)
        XCTAssertNotNil(model.alerts.error)
        XCTAssertNotEqual(model.alerts.error?.title, before)
        model.change { $0.language = "" }
    }

    func testALibraryThatCannotBeOpenedIsToldAndTriedAgain() async throws {
        let library = folder.appending(path: "library.db")
        try FileManager.default.createDirectory(at: library, withIntermediateDirectories: true)
        let model = AppModel()
        await model.open()
        guard case .failed(.libraryBusy) = model.opening else { return XCTFail("\(model.opening)") }
        try FileManager.default.removeItem(at: library)
        await model.open()
        XCTAssertEqual(model.opening, .open)
        await model.close()
    }
}
