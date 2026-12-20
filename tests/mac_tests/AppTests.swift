// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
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

    func testEveryPageHasItsNameInBothLanguages() {
        for words in [Words(language: "en"), Words(language: "zh-Hant")] {
            for tag in PageTag.allCases { XCTAssertNotEqual(words(tag.title), tag.title) }
        }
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
