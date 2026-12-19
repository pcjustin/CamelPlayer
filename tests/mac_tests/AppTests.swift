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
        trail.choose(.albums)
        trail.open(.album(1, title: "One"))
        trail.open(.album(1, title: "One"))
        trail.open(.search("two"))
        XCTAssertNil(trail.selected)
        trail.goBack()
        XCTAssertEqual(trail.page, .album(1, title: "One"))
        trail.goBack()
        XCTAssertEqual(trail.selected, .albums)
        XCTAssertFalse(trail.canGoBack)
        trail.open(.artist("Three"))
        trail.choose(.home)
        XCTAssertFalse(trail.canGoBack, "choosing a page starts afresh")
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
        XCTAssertEqual(WindowKey.of(right, editing: true, controlFocused: false), .toText)
        XCTAssertEqual(WindowKey.of(right, editing: false, controlFocused: false), .pass, "the menu has it")
    }

    func testTheGuideShowsOnceAndTheSettingsChosenAreKept() async throws {
        let first = AppModel()
        await first.open()
        XCTAssertEqual(first.opening, .open)
        XCTAssertTrue(first.guideShown)
        await first.addFolders([folder.appending(path: "music")])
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
