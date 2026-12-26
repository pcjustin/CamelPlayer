// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import CoreText
import SwiftUI
import XCTest

final class LookTests: XCTestCase {
    private let blue = ui.Rgb(r: 0x29, g: 0x8E, b: 0xCC)

    private func hex(_ color: NSColor) -> String {
        [color.alphaComponent, color.redComponent, color.greenComponent, color.blueComponent]
            .map { String(format: "%02X", Int(($0 * 255).rounded())) }.joined()
    }

    func testAPaintFollowsTheTheme() {
        let shown = [Look.Theme.light, .dark, .black].map { theme in
            let look = Look(theme: theme, accent: blue)
            return [Paint.textFillColorPrimary, .solidBackgroundFillColorBase, .cardStrokeColorDefault].map { hex(look.nsColor($0)) }
        }
        XCTAssertEqual(shown, [["E4000000", "FFF3F3F3", "0F000000"], ["FFFFFFFF", "FF202020", "19000000"],
                               ["FFFFFFFF", "FF000000", "29FFFFFF"]])
    }

    func testTheAccentsShadesAreThoseWindowsMakes() {
        let light = Look(theme: .light, accent: blue), dark = Look(theme: .dark, accent: blue)
        XCTAssertEqual(hex(light.nsColor(.accentFillColorDefault)), "FF" + shade(2))
        XCTAssertEqual(hex(dark.nsColor(.accentFillColorDefault)), "FF" + shade(5))
        XCTAssertEqual(hex(dark.nsColor(.accentFillColorSecondary)), "E6" + shade(5))
        XCTAssertEqual(hex(light.nsColor(.accentTextFillColorPrimary)), "FF" + shade(1))
    }

    private func shade(_ index: Int) -> String {
        let rgb = ui.accentShades(blue)[index]
        return String(format: "%02X%02X%02X", rgb.r, rgb.g, rgb.b)
    }

    func testTextOnAPaleAccentTurnsDark() {
        let pale = Look(theme: .light, accent: ui.Rgb(r: 0xFF, g: 0xF0, b: 0x90))
        XCTAssertEqual(hex(pale.nsColor(.textOnAccentFillColorPrimary)), "FF000000")
        XCTAssertEqual(hex(Look(theme: .light, accent: blue).nsColor(.textOnAccentFillColorPrimary)), "FFFFFFFF")
    }

    func testMoreContrastDarkensSecondaryTextAndLines() {
        for theme in [Look.Theme.light, .dark, .black] {
            let plain = Look(theme: theme, accent: blue), strong = Look(theme: theme, accent: blue, contrast: true)
            XCTAssertNotEqual(plain, strong)
            XCTAssertEqual(hex(strong.nsColor(.textFillColorSecondary)), hex(plain.nsColor(.textFillColorPrimary)))
            XCTAssertEqual(hex(strong.nsColor(.nowPlayingSecondaryText)), hex(plain.nsColor(.nowPlayingText)))
            for line in [Paint.cardStrokeColorDefault, .dividerStrokeColorDefault, .controlStrokeColorDefault, .surfaceStrokeColorFlyout] {
                XCTAssertEqual(hex(strong.nsColor(line)), hex(plain.nsColor(.controlStrongStrokeColorDefault)))
            }
            XCTAssertEqual(hex(strong.nsColor(.textFillColorDisabled)), hex(plain.nsColor(.textFillColorDisabled)))
        }
    }

    func testThePlayedPartIsToldFromTheRest() {
        let white = ui.Rgb(r: 0xFF, g: 0xFF, b: 0xFF)
        XCTAssertEqual(hex(Look(theme: .light, accent: white).played), "FF4F4F4F")
        for theme in [Look.Theme.dark, .black] { XCTAssertEqual(hex(Look(theme: theme, accent: white).played), "FFFFFFFF") }
        for theme in [Look.Theme.light, .dark, .black] {
            let look = Look(theme: theme, accent: blue)
            XCTAssertEqual(hex(look.played), hex(look.nsColor(.accentFillColorDefault)))
        }
    }

    func testBothLanguagesHaveTheTexts() {
        let chinese = Words(language: "zh-Hant"), english = Words(language: "en")
        XCTAssertEqual(chinese("Nav_Albums.Content"), "專輯")
        XCTAssertEqual(english("Nav_Albums.Content"), "Albums")
        XCTAssertEqual(english("No_Such_Text"), "No_Such_Text")
    }

    func testValuesGoIntoTheTextInOnePass() {
        let words = Words(language: "en")
        XCTAssertEqual(words("{1} of {0}, {7}", "{1}", "two"), "two of {1}, {7}")
        XCTAssertTrue(words.counted("Library_Albums", 1234).contains("1,234"))
        XCTAssertNotEqual(words.counted("Library_Albums", 1), "Library_Albums_One")
    }

    func testEachIconIsTheGlyphItsTableNames() {
        for icon in Icon.all {
            let font = icon.ctFont(size: 20)
            var code = Array(icon.character.utf16), glyphs = [CGGlyph](repeating: 0, count: 2)
            XCTAssertTrue(CTFontGetGlyphsForCharacters(font, &code, &glyphs, code.count), icon.name)
            let name = CTFontCopyNameForGlyph(font, glyphs[0]) as String?
            XCTAssertEqual(name, "ic_fluent_\(icon.name)_20_\(icon.font.rawValue.lowercased())")
        }
        XCTAssertGreaterThan(Icon.all.count, 50)
    }

    func testTheSizesAreThoseOfTheXaml() {
        XCTAssertEqual(MainWindowSize.SettingsCardStyle.padding, EdgeInsets(top: 16, leading: 20, bottom: 16, trailing: 20))
        XCTAssertEqual(Corner.control, 4)
        XCTAssertEqual(TextStyle.title.size, 28)
    }
}
