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

    func testAnAddressTypedAndTheFolderAbove() {
        XCTAssertEqual(typedAddress(" 192.168.1.20 ").map { "\($0.host) \($0.port)" }, "192.168.1.20 9440")
        XCTAssertEqual(typedAddress("study.local:9441").map { "\($0.host) \($0.port)" }, "study.local 9441")
        for wrong in ["", " ", ":9440", "study:", "study:0", "study:70000", "study:x"] { XCTAssertNil(typedAddress(wrong), wrong) }
        let above = ["/": "", "/Volumes": "", "/Volumes/Music": "/Volumes", "/Volumes/Music/": "/Volumes", "C:\\": "", "C:\\Music": "C:\\",
                     "C:\\Music\\Jazz": "C:\\Music", "\\\\NAS\\Music": "\\\\NAS", "\\\\NAS": ""]
        for (path, folder) in above { XCTAssertEqual(folderAbove(path), folder, path) }
    }

    func testPairingNamesTheComputerThatNeedsAnUpdate() {
        let chosen = camel.ControlledServer(id: "a", name: "Study", host: "192.168.1.20", port: 9440)
        let typed = camel.ControlledServer(id: "", name: "", host: "192.168.1.20", port: 9440)
        XCTAssertTrue(notPaired(with: chosen, ServerFault.serverTooOld("0.6.4"), words).hasPrefix("CamelPlayer on Study needs an update\nIt runs CamelPlayer 0.6.4,"))
        XCTAssertTrue(notPaired(with: typed, ServerFault.thisTooOld("0.9.0"), words).hasPrefix("This computer’s CamelPlayer needs an update to control CamelPlayer on 192.168.1.20\nThat computer runs CamelPlayer 0.9.0, this one"))
        XCTAssertTrue(notPaired(with: chosen, ServerFault.other("closed"), words).hasPrefix("192.168.1.20:9440 does not answer."))
    }

    func testWhatAnotherDeviceDidIsSaidOnce() {
        func zone(_ id: String, _ serial: UInt64, _ kind: String, by device: String) -> Server.ZoneSnapshot {
            var zone = Server.ZoneSnapshot()
            (zone.id, zone.name) = (std.string(id), std.string("Zone \(id)"))
            (zone.change.serial, zone.change.kind, zone.change.device, zone.change.name) = (serial, std.string(kind), std.string(device), "Study")
            return zone
        }
        var changes = Changes(), told = Server.Snapshot()
        (told.selectedZone, told.zones) = ("a", .init([zone("a", 3, "paused", by: "study"), zone("b", 0, "", by: "")]))
        XCTAssertNil(changes.take(told, own: "me"))
        told.zones = .init([zone("a", 4, "stopped", by: "study"), zone("b", 0, "", by: "")])
        XCTAssertEqual(changes.take(told, own: "me")?.key, "Change_stopped")
        XCTAssertNil(changes.take(told, own: "me"))
        told.zones = .init([zone("a", 5, "paused", by: "me"), zone("b", 0, "", by: "")])
        XCTAssertNil(changes.take(told, own: "me"))
        told.zones = .init([zone("a", 6, "transferred", by: "study"), zone("b", 0, "", by: "")])
        (told.transfer.serial, told.transfer.from, told.transfer.to, told.selectedZone) = (1, "a", "b", "b")
        let moved = changes.take(told, own: "me")
        XCTAssertEqual([moved?.key, moved?.name], ["Change_moved", "Zone b"])
        (told.notice.serial, told.notice.kind, told.notice.device, told.notice.zone) = (1, "deleted", "study", "DAC")
        let gone = changes.take(told, own: "me")
        XCTAssertEqual([gone?.key, gone?.name], ["Change_deleted", "DAC"])
        for key in ["paused", "stopped", "replaced", "transferred", "moved", "deleted", "statisticsReset", "libraryRebuilt", "playbackReset"] {
            XCTAssertNotEqual(words("Change_\(key)"), "Change_\(key)")
        }
    }

    func testAWindowsServersOutputsAreListed() {
        var told = Server.Snapshot(), dac = Server.DeviceInfo()
        told.settings.backend = .CoreAudio
        (dac.id, dac.name) = ("c-builtin", "MacBook Speakers")
        told.devices.coreaudio.push_back(dac)
        XCTAssertFalse(Zones(told, words).outputs.contains { $0.backend == .Wasapi }, "of a Mac")
        (dac.id, dac.name) = ("{0.0.0}", "DAC")
        told.devices.coreaudio.clear()
        told.devices.wasapi.push_back(dac)
        XCTAssertEqual(Zones(told, words).outputs.filter { $0.backend == .Wasapi }.map { String($0.id) }.sorted(), ["", "{0.0.0}"])
        var row = Server.OutputRow()
        row.backend = .Wasapi
        XCTAssertEqual(Zones(told, words).label(row), "Windows default device (WASAPI)")
        row.backend = .CoreAudio
        XCTAssertEqual(Zones(told, words).label(row), "Mac default output (CoreAudio)")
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

    private func withEveryKindOfOutput() -> AppModel {
        let model = AppModel()
        var devices = Server.DeviceCatalog()
        for (kind, backend) in [("c", camel.Backend.CoreAudio), ("w", .Wasapi), ("a", .Asio), ("k", .Ks), ("n", .Network), ("p", .AirPlay)] {
            var row = Server.OutputRow()
            (row.backend, row.id, row.name) = (backend, std.string(kind), std.string("Device \(kind)"))
            var device = Server.DeviceInfo()
            (device.id, device.name) = (row.id, row.name)
            devices.coreaudio.push_back(device)
            model.change { $0 = Bridge.withOutputEnabled($0, row, true, devices) }
        }
        model.change { $0 = Bridge.withHQPlayer($0, "hq:4321", devices) }
        return model
    }

    func testEverySettingsPageHasItsTextsAndRowsOfItsOwn() {
        let model = withEveryKindOfOutput(), state = SettingsState()
        for language in ["en-US", "zh-TW"] {
            model.change { $0.language = std.string(language) }
            let pages = SettingsPages(model: model, state: state).every
            XCTAssertEqual(pages.filter { if case .output = $0.place { true } else { false } }.count, Zones(model.outputsShown, model.words).outputs.count)
            for (_, trail, page) in pages {
                let rows = page.groups.flatMap(\.rows)
                XCTAssertEqual(Set(rows.map(\.id)).count, rows.count, trail)
                let texts = [trail, page.title, page.subtitle] + page.groups.flatMap { [$0.title, $0.note] } + rows.flatMap { [$0.title, $0.note, $0.words] }
                for text in texts { XCTAssertNil(text.firstMatch(of: /\b[A-Z][A-Za-z0-9]+_[A-Z][A-Za-z0-9]+/), "\(language) \(trail): \(text)") }
            }
        }
    }

    func testListenBrainzAsksForItsTokenAndThenNamesTheAccount() {
        let model = withEveryKindOfOutput()
        for language in ["en-US", "zh-TW"] {
            let state = SettingsState()
            model.change { ($0.language, $0.listenBrainz) = (std.string(language), false) }
            var rows: [SettingsRow] { SettingsPages(model: model, state: state).connections.groups.flatMap(\.rows) }
            let words = model.words, token = words("ListenBrainz_Token"), account = words("ListenBrainz_Connected", "listener")
            XCTAssertTrue(rows.contains { $0.title == words("Settings_ListenBrainz.OnContent") })
            XCTAssertFalse(rows.contains { $0.title == token })

            model.change { $0.listenBrainz = true }
            XCTAssertEqual(rows.first { $0.title == token }?.note, words("ListenBrainz_TokenNote"))
            state.listenBrainzSaid = words("ListenBrainz_TokenRefused")
            XCTAssertEqual(rows.first { $0.title == token }?.note, words("ListenBrainz_TokenRefused"))

            state.listenBrainz.user = "listener"
            XCTAssertFalse(rows.contains { $0.title == token })
            XCTAssertEqual(rows.first { $0.title == account }?.note, "")
            (state.listenBrainz.waiting, state.listenBrainz.problem) = (3, .Unreachable)
            XCTAssertEqual(rows.first { $0.title == account }?.note, words("ListenBrainz_Unreachable") + " " + words("ListenBrainz_Waiting", "3"))
        }
    }

    func testASearchFindsEachSettingOnceAndItsPage() {
        _ = NSApplication.shared
        let model = withEveryKindOfOutput(), state = SettingsState()
        model.change { $0.language = "en-US" }
        let pages = SettingsPages(model: model, state: state).every
        func find(_ query: String) -> [SettingsHit] { SettingsHit.find(query, in: pages) }

        XCTAssertEqual(find("WAVEFORM").first?.place, .library)
        XCTAssertEqual(find("traditional").count, 0)
        XCTAssertEqual(find("繁體").first?.place, .interface, "a choice in a menu")
        XCTAssertEqual(find("filter phase").map(\.folded), [true], "once for every output, under Advanced")
        let crossfade = find("crossfade")
        XCTAssertEqual(crossfade.first?.row.title, words("Settings_Crossfade.Text"))
        XCTAssertEqual(crossfade.filter { $0.row.title == words("Settings_Crossfade.Text") }.count, 1)
        XCTAssertEqual(find("cut-off").first?.trail, "DSP › Crossfeed")
        XCTAssertTrue(find("zzz").isEmpty)
        XCTAssertLessThanOrEqual(find("e").count, 40)

        state.query = "filter phase"
        state.open(find("filter phase")[0])
        XCTAssertTrue(state.advanced && state.query.isEmpty)
        XCTAssertEqual(state.hit, words("Settings_FilterPhase.Header"))

        XCTAssertTrue(state.canGoBack)
        state.goBack()
        XCTAssertEqual(state.place, .outputs)
        XCTAssertFalse(state.canGoBack)
    }

    func testAnOutputNotInUseTakesItsVolumeControlDspAndPresets() throws {
        let model = withEveryKindOfOutput()
        let rows = Zones(model.outputsShown, model.words).outputs
        let inUse = OutputScope(model, EditedOutput(try XCTUnwrap(rows.first(where: \.selected)))).settings.volume.mode
        let asio = EditedOutput(try XCTUnwrap(rows.first { $0.backend == .Asio && $0.id == "a" }))
        OutputScope(model, asio).change { $0.volume.mode = .Software }
        OutputScope(model, asio).change { $0 = Bridge.withEqPreset($0, "Warm", $0.eq.bands) }
        OutputScope(model, asio).change { $0.eq.enabled = true }
        XCTAssertEqual(OutputScope(model, asio).settings.volume.mode, .Software)
        XCTAssertTrue(OutputScope(model, asio).settings.eq.enabled)
        XCTAssertEqual(model.settings.volume.mode, inUse)
        XCTAssertFalse(model.settings.eq.enabled)
        XCTAssertEqual(model.settings.eq.presets.map { String($0.name) }, ["Warm"])
        model.change { $0 = Bridge.outputReset($0, .Asio, "a", model.devices) }
        XCTAssertEqual(OutputScope(model, asio).settings.volume.mode, .Software)
        XCTAssertFalse(OutputScope(model, asio).settings.eq.enabled)
        XCTAssertEqual(model.settings.eq.presets.count, 1)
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
