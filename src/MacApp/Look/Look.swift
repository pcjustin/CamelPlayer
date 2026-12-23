// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// What the generated Tokens.swift is made of: the Windows app's colors, texts and icons, as the Mac shows them.
import AppKit
import CamelServer
import SwiftUI

/// A WinUI brush: its color in the light, the dark and the black theme.
struct Paint: Equatable {
    enum Fill: Equatable {
        /// 0xAARRGGBB
        case fixed(UInt32)
        /// A shade of the accent, from Dark3 (0) over the accent itself (3) to Light3 (6), and its opacity.
        case accent(Int, Double)
    }

    let light, dark, black: Fill
}

/// How the window looks now: the theme, and the accent the user chose or the Mac's own.
struct Look: Equatable {
    enum Theme { case light, dark, black }

    var theme: Theme
    var accent: ui.Rgb

    static func == (a: Look, b: Look) -> Bool {
        a.theme == b.theme && (a.accent.r, a.accent.g, a.accent.b) == (b.accent.r, b.accent.g, b.accent.b)
    }

    /// The Mac's accent color as it stands.
    static var systemAccent: ui.Rgb {
        let color = NSColor.controlAccentColor.usingColorSpace(.sRGB) ?? .systemBlue
        func channel(_ value: CGFloat) -> UInt8 { UInt8((min(max(value, 0), 1) * 255).rounded()) }
        return ui.Rgb(r: channel(color.redComponent), g: channel(color.greenComponent), b: channel(color.blueComponent))
    }

    func nsColor(_ paint: Paint) -> NSColor {
        // Unreadable on some accents otherwise, as on Windows.
        if paint == .textOnAccentFillColorPrimary || paint == .textOnAccentFillColorSecondary {
            return color(ui.textOnAccent(accent, theme != .light), alpha: alpha(of: fill(paint)))
        }
        switch fill(paint) {
        case .fixed(let argb):
            let rgb = ui.Rgb(r: UInt8(argb >> 16 & 0xFF), g: UInt8(argb >> 8 & 0xFF), b: UInt8(argb & 0xFF))
            return color(rgb, alpha: alpha(of: .fixed(argb)))
        case .accent(let shade, let opacity):
            return color(ui.accentShades(accent)[shade], alpha: opacity)
        }
    }

    func color(_ paint: Paint) -> Color { Color(nsColor: nsColor(paint)) }

    /// The played part of the position bar, beside the rest of it as it shows on the page.
    var played: NSColor {
        let rest = nsColor(.controlStrongFillColorDefault), page = nsColor(.solidBackgroundFillColorBase)
        let grey = rest.redComponent * rest.alphaComponent + page.redComponent * (1 - rest.alphaComponent)
        let level = UInt8((grey * 255).rounded())
        return color(ui.playedBeside(ui.Rgb(r: level, g: level, b: level), accent, theme != .light), alpha: 1)
    }

    private func fill(_ paint: Paint) -> Paint.Fill {
        switch theme {
        case .light: paint.light
        case .dark: paint.dark
        case .black: paint.black
        }
    }

    private func alpha(of fill: Paint.Fill) -> Double {
        switch fill {
        case .fixed(let argb): Double(argb >> 24) / 255
        case .accent(_, let opacity): opacity
        }
    }

    private func color(_ rgb: ui.Rgb, alpha: Double) -> NSColor {
        NSColor(srgbRed: Double(rgb.r) / 255, green: Double(rgb.g) / 255, blue: Double(rgb.b) / 255, alpha: alpha)
    }
}

extension EnvironmentValues {
    @Entry var look = Look(theme: .light, accent: Look.systemAccent)
}

/// A step of WinUI's type ramp, in the system font.
struct TextStyle {
    let size: CGFloat
    let weight: Font.Weight

    var font: Font { .system(size: size, weight: weight) }
}

/// A Fluent UI System Icon, standing in for a Segoe Fluent Icons glyph.
struct Icon {
    enum Face: String {
        case regular = "Regular"
        case filled = "Filled"
    }

    let character: String
    let font: Face
    let name: String

    func ctFont(size: CGFloat) -> CTFont {
        CTFontCreateWithFontDescriptor(Self.faces[font]!, size, nil)
    }

    func text(size: CGFloat) -> some View { Outline(icon: self, size: size).frame(width: size, height: size) }

    /// Filled as a shape: drawn as text, macOS thickens some contours of these fonts and thins others.
    private struct Outline: Shape {
        let icon: Icon
        let size: CGFloat

        nonisolated func path(in rect: CGRect) -> Path {
            let font = icon.ctFont(size: size)
            var units = Array(icon.character.utf16), glyphs = [CGGlyph](repeating: 0, count: units.count)
            CTFontGetGlyphsForCharacters(font, &units, &glyphs, units.count)
            // The middle of the line in the middle of the frame, as text has it.
            var place = CGAffineTransform(scaleX: 1, y: -1)
                .translatedBy(x: rect.midX - size / 2, y: -rect.midY - (CTFontGetAscent(font) - CTFontGetDescent(font)) / 2)
            return Path(CTFontCreatePathForGlyph(font, glyphs[0], &place) ?? CGPath(rect: .zero, transform: nil))
        }
    }

    nonisolated(unsafe) private static let faces: [Face: CTFontDescriptor] = [Face.regular, .filled].reduce(into: [:]) {
        let file = lookBundle.url(forResource: "FluentSystemIcons-\($1.rawValue)", withExtension: "ttf")!
        $0[$1] = (CTFontManagerCreateFontDescriptorsFromURL(file as CFURL) as! [CTFontDescriptor])[0]
    }
}

/// The texts of the Windows app's .resw files, under the same keys.
struct Words {
    let language: String?
    private let bundle: Bundle

    /// `language` is "en" or "zh-Hant"; nil takes the one of the Mac's languages that fits best.
    init(language: String? = nil) {
        self.language = language
        let name = language ?? lookBundle.preferredLocalizations.first ?? "en"
        bundle = lookBundle.path(forResource: name, ofType: "lproj").flatMap(Bundle.init(path:)) ?? lookBundle
    }

    /// The text with {0}, {1}... replaced by `values`; the key itself when there is no such text.
    func callAsFunction(_ key: String, _ values: String...) -> String { filled(key, values) }

    /// `key`'s text for a number, or `key`_One's for one.
    func counted(_ key: String, _ number: Int) -> String {
        filled(number == 1 ? key + "_One" : key, [number.formatted(.number.locale(Locale(identifier: "en_US")))])
    }

    private func filled(_ key: String, _ values: [String]) -> String {
        bundle.localizedString(forKey: key, value: key, table: nil).replacing(/\{(\d{1,3})\}/) { match in
            let index = Int(match.1)!
            return index < values.count ? values[index] : String(match.0)
        }
    }
}

private final class InThisBundle {}
private let lookBundle = Bundle(for: InThisBundle.self)
