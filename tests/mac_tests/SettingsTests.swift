// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import XCTest

@MainActor
final class SettingsTests: XCTestCase {
    private let words = Words(language: "en")

    func testALongNoteFoldsToItsFirstSentence() {
        XCTAssertEqual(Note.firstSentence("At 0.5 dB it clips. The rest."), "At 0.5 dB it clips.")
        XCTAssertEqual(Note.firstSentence("第一句。第二句。"), "第一句。")
        XCTAssertNil(Note.firstSentence("Only one."))
        XCTAssertNil(Note.firstSentence("只有一句。"))
    }

    func testWhatAnOutputsChoicesLeaveToOthers() {
        var settings = camel.CoreAudioSettings()
        settings.dsdOutput = .Dop
        var rules = RateRules(settings, enabled: true, mono: false)
        XCTAssertTrue(rules.rate && rules.dsdUpsampling && rules.dspOnDsd && rules.dsdPcmRate)
        XCTAssertFalse(rules.upsamples || rules.multiple || rules.dspOnDsdShown)

        settings.dsdUpsampling.mode = .Highest
        settings.dsdUpsampling.pcm = true
        rules = RateRules(settings, enabled: true, mono: false)
        XCTAssertTrue(rules.upsamples && rules.pcmDsdRate && rules.dspOnDsdShown)
        XCTAssertFalse(rules.rate || rules.pcmDsdRateFree || rules.dspOnDsd)

        settings.dsdOutput = .Pcm
        settings.upsampling = .IntegerMultiple
        rules = RateRules(settings, enabled: true, mono: false)
        XCTAssertTrue(rules.rate && rules.multiple)
        XCTAssertFalse(rules.upsamples || rules.dsdUpsampling || rules.dsdPcmRate)

        rules = RateRules(settings, enabled: false, mono: false)
        XCTAssertFalse(rules.rate || rules.filter || rules.shape)
    }

    func testTheEqualizersCurveAndPresets() throws {
        let scale = EqScale(size: CGSize(width: 600, height: 220))
        XCTAssertEqual([scale.x(20), scale.x(20000), scale.y(0)], [0, 600, 110])
        XCTAssertEqual(scale.hz(scale.x(1000)), 1000, accuracy: 1e-6)
        XCTAssertEqual(scale.db(scale.y(-7.5)), -7.5, accuracy: 1e-6)

        var settings = Server.SettingsDto(), bands = Array(camel.defaultEqBands())
        XCTAssertEqual(EqScale.range(for: bands), 12)
        (bands[2].gainDb, bands[2].channels) = (-13, .Left)
        XCTAssertEqual(EqScale.range(for: bands), 18)
        settings.eq.bands = .init(bands)
        let response = Bridge.eqResponse(settings.eq, 48000), at = Int((scale.x(1000) / 600 * 255).rounded())
        XCTAssertEqual(response.leftDb.count, 256)
        XCTAssertEqual(response.leftDb[at], -13, accuracy: 0.1)
        XCTAssertEqual(response.rightDb[at], 0, accuracy: 0.1)

        let file = FileManager.default.temporaryDirectory.appending(path: "Café \(UUID().uuidString).txt")
        defer { try? FileManager.default.removeItem(at: file) }
        try Data(String(Bridge.eqText(settings.eq, 48000)).utf8).write(to: file)
        let found = Bridge.importEq(settings, std.string(file.path(percentEncoded: false)))
        XCTAssertTrue(found.read && found.settings.eq.enabled && found.held.empty() && found.dropped.empty())
        XCTAssertEqual(String(found.settings.eq.preset), file.deletingPathExtension().lastPathComponent)
        XCTAssertEqual(found.settings.eq.bands.map(\.gainDb), bands.map(\.gainDb))
        let again = Bridge.withEqPreset(found.settings, found.settings.eq.preset, camel.defaultEqBands())
        XCTAssertEqual(again.eq.presets.count, 1)
        XCTAssertFalse(Bridge.importEq(settings, "/nowhere.txt").read)
    }

    func testWhatAnImpulseResponseHolds() {
        var about = Bridge.ImpulseAbout()
        (about.channels, about.frames, about.convertedFrom) = (2, 96000, 44100)
        about.rates = .init([44100, 96000] as [UInt32])
        XCTAssertEqual(words.impulse(about, 48000),
                       "Stereo, 96000 samples (2.00 s) at 48 kHz. Rates in the file: 44.1, 96 kHz. Converted from 44.1 kHz and cached.")
        about.problem = "Convolution_Layout"
        XCTAssertEqual(words.impulse(about, 48000), words("Convolution_Layout"))
    }

    func testAnOutputsDspInALine() {
        var settings = Server.SettingsDto()
        settings.replayGain.mode = .Off
        XCTAssertEqual(words.dsp(settings), words("Output_DspNone"))
        settings.crossfeed.enabled = true
        settings.mono = true
        XCTAssertEqual(words.dsp(settings), "\(words("Dsp_NodeCrossfeed")) → \(words("Dsp_NodeMono"))")
    }

    func testHotkeysTranslateToTheMacsKeysAndBack() throws {
        let hotkeys = camel.HotkeySettings()
        XCTAssertEqual(Hotkeys.Action.allCases.map { hotkeys[$0].described }, ["⌥⌘↓", "⌥⌘←", "⌥⌘→", ""])
        XCTAssertEqual(hotkeys.playPause.combination, Combination(code: 125, modifiers: 0x0900))

        func press(_ code: UInt16, _ flags: NSEvent.ModifierFlags) throws -> camel.Hotkey? {
            camel.Hotkey(try XCTUnwrap(NSEvent.keyEvent(
                with: .keyDown, location: .zero, modifierFlags: flags, timestamp: 0, windowNumber: 0, context: nil, characters: "",
                charactersIgnoringModifiers: "", isARepeat: false, keyCode: code)))
        }
        let pressed = try XCTUnwrap(press(35, [.control, .shift]))
        XCTAssertEqual([pressed.modifiers, pressed.key], [6, 0x50], "Ctrl, Shift and P, as Windows writes them")
        XCTAssertEqual(pressed.combination, Combination(code: 35, modifiers: 0x1200))
        XCTAssertTrue(pressed.described.hasPrefix("⌃⇧") && pressed.described.count == 3)
        XCTAssertNil(try press(35, .shift), "a key typed")
        XCTAssertNil(try press(56, .command), "⇧ alone")
    }
}
