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

    func testAnOutputsDspInALine() {
        var settings = Server.SettingsDto()
        settings.replayGain.mode = .Off
        XCTAssertEqual(words.dsp(settings), words("Output_DspNone"))
        settings.crossfeed.enabled = true
        settings.mono = true
        XCTAssertEqual(words.dsp(settings), "\(words("Dsp_NodeCrossfeed")) → \(words("Dsp_NodeMono"))")
    }
}
