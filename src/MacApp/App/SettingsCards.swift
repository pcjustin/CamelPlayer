// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI
import UniformTypeIdentifiers

/// A whole number as the app writes it, as 12,345.
private func count(_ number: Int64) -> String { number.formatted(.number.locale(Locale(identifier: "en_US"))) }

// MARK: Library

struct LibrarySettings: View {
    let model: AppModel
    let progress: SettingsProgress
    @State private var chosen: Int64?
    @State private var adding = false
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words, frame = RoundedRectangle(cornerRadius: Corner.control)
        if !model.roots.isEmpty {
            ScrollView {
                VStack(spacing: 0) {
                    ForEach(model.roots, id: \.id) { root in
                        Button { chosen = root.id } label: { line(root) }
                            .buttonStyle(SubtleButtonStyle(selected: chosen == root.id))
                            .accessibilityAddTraits(chosen == root.id ? .isSelected : [])
                    }
                }
                .padding(2)
            }
            .frame(maxHeight: 240).fixedSize(horizontal: false, vertical: true)
            .overlay { frame.strokeBorder(look.color(.cardStrokeColorDefault)) }
            .accessibilityElement(children: .contain)
            .accessibilityLabel(words("Settings_Library.Text"))
        }
        if let root = model.roots.first(where: { $0.id == chosen }) {
            Switch(name: words("Settings_OneAtATime.Header"),
                   text: words(root.oneAtATime ? "Settings_OneAtATime.OnContent" : "Settings_OneAtATime.OffContent"),
                   on: Binding { root.oneAtATime } set: { on in
                let id = root.id
                Task {
                    _ = try? await model.link?.read { bridge, _ in bridge.setOneAtATime(id, on) }
                    await model.readRoots()
                }
            })
            Note(words("Settings_OneAtATimeNote.Text"))
        }
        if progress.scan.scans > 0 {
            Note(progress.scan.finishing == progress.scan.scans ? words("Library_Finishing")
                : words("Library_Scanning", count(progress.scan.checked), count(progress.scan.found)))
        }
        Choice(name: words("Settings_ScanSpeed.Header"), width: 240, value: model.setting(\.scanSpeed) { $0.scanSpeed = $1 }, choices: [
            (camel.ScanSpeed.Low, words("Settings_ScanSpeedLow.Content")), (.Medium, words("Settings_ScanSpeedMedium.Content")),
            (.High, words("Settings_ScanSpeedHigh.Content")),
        ])
        Note(words("Settings_ScanSpeedNote.Text"))
        let anyTime = model.settings.waveform.anyTime
        Switch(name: words("Settings_AnalysisAnyTime.Header"),
               text: words(anyTime ? "Settings_AnalysisAnyTime.OnContent" : "Settings_AnalysisAnyTime.OffContent"),
               on: model.setting(\.waveform.anyTime) { $0.waveform.anyTime = $1 })
        HStack(spacing: 12) {
            let times = stride(from: Int32(0), to: 24 * 60, by: 15).map { ($0, String(format: "%02d:%02d", $0 / 60, $0 % 60)) }
            Choice(name: words("Settings_AnalysisFrom.Header"), width: 110,
                   value: model.setting(\.waveform.fromMinute) { $0.waveform.fromMinute = $1 }, choices: times)
            Choice(name: words("Settings_AnalysisTo.Header"), width: 110,
                   value: model.setting(\.waveform.toMinute) { $0.waveform.toMinute = $1 }, choices: times)
        }
        .disabled(anyTime)
        Note(words("Settings_AnalysisNote.Text"))
        HStack(spacing: 8) {
            Button(words("Settings_AddFolder.Content")) { adding = true }.buttonStyle(FilledButtonStyle(accent: true))
                .fileImporter(isPresented: $adding, allowedContentTypes: [.folder], allowsMultipleSelection: true) { chosen in
                    if case .success(let folders) = chosen { Task { await model.addFolders(folders) } }
                }
            Button(words("Settings_RemoveFolder.Content")) {
                if let root = model.roots.first(where: { $0.id == chosen }) { Task { await model.askRemove(root) } }
            }
            .disabled(!model.roots.contains { $0.id == chosen })
            Button(words("Settings_ScanNow.Content")) {
                Task {
                    await model.scan()
                    await progress.read(model)
                }
            }
            .disabled(progress.scan.scans > 0)
        }
        .buttonStyle(FilledButtonStyle())
        files
    }

    private func line(_ root: Server.LibraryRootInfo) -> some View {
        let words = model.words
        let marks = [root.oneAtATime ? words("Settings_OneAtATimeMark") : "", root.online ? "" : words("Settings_FolderOffline")]
            .filter { !$0.isEmpty }.map { " (\($0))" }.joined()
        return VStack(alignment: .leading, spacing: 0) {
            Text(String(root.name) + marks).lineLimit(1)
            Text(String(root.location)).font(TextStyle.caption.font).lineLimit(1).truncationMode(.middle)
                .foregroundStyle(look.color(.textFillColorSecondary))
        }
        .help(String(root.path))
        .padding(EdgeInsets(top: 6, leading: 12, bottom: 6, trailing: 12))
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    @ViewBuilder private var files: some View {
        let words = model.words, check = progress.files
        GroupHeader(words("FileCheck_Header.Text"))
        Note(words("FileCheck_Note.Text"))
        HStack(spacing: 12) {
            Button(words(check.running ? "FileCheck_Stop" : "FileCheck_Now")) {
                let start = !check.running
                Task {
                    _ = try? await model.link?.read { bridge, _ in bridge.checkFiles(start) }
                    await progress.read(model)
                }
            }
            .buttonStyle(FilledButtonStyle())
            Note(checked(check))
        }
        if check.running {
            ProgressView(value: check.total > 0 ? Double(check.checked) / Double(check.total) : nil).accessibilityLabel(checked(check))
        }
        Switch(name: words("FileCheck_Monthly.Header"), text: words(check.monthly ? "FileCheck_Monthly.OnContent" : "FileCheck_Monthly.OffContent"),
               on: Binding { check.monthly } set: { on in
            Task {
                _ = try? await model.link?.read { bridge, _ in bridge.checkFilesMonthly(on) }
                await progress.read(model)
            }
        })
        if !progress.problems.isEmpty {
            ScrollView {
                LazyVStack(spacing: 0) {
                    ForEach(progress.problems, id: \.file) { problem in
                        let path = String(problem.path)
                        HStack(spacing: 12) {
                            VStack(alignment: .leading, spacing: 0) {
                                Text(path).lineLimit(1).truncationMode(.middle).help(path)
                                Text(words(problem.kind.key)).foregroundStyle(look.color(.textFillColorSecondary)).help(String(problem.detail))
                            }
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .accessibilityElement(children: .combine)
                            Button(words("FileDetails_OpenFolder")) {
                                NSWorkspace.shared.activateFileViewerSelecting([URL(filePath: path)])
                            }
                            .buttonStyle(FilledButtonStyle())
                            .accessibilityLabel("\(words("FileDetails_OpenFolder")), \(path)")
                        }
                        .padding(EdgeInsets(top: 4, leading: 12, bottom: 4, trailing: 12))
                    }
                }
            }
            .frame(maxHeight: 300).fixedSize(horizontal: false, vertical: true)
            .overlay { RoundedRectangle(cornerRadius: Corner.control).strokeBorder(look.color(.cardStrokeColorDefault)) }
            .accessibilityElement(children: .contain)
            .accessibilityLabel(words("FileCheck_List.AutomationProperties.Name"))
        }
    }

    private func checked(_ check: Server.FileCheckProgress) -> String {
        let words = model.words
        if check.running { return words("FileCheck_Running", count(check.checked), count(check.total)) }
        if check.completed == 0 { return words("FileCheck_Never") }
        let format = DateFormatter()
        (format.locale, format.dateFormat) = (Locale(identifier: "en_US_POSIX"), "yyyy-MM-dd")
        let day = format.string(from: Date(timeIntervalSince1970: TimeInterval(check.completed)))
        return check.problems == 0 ? words("FileCheck_AllSound", day)
            : words("FileCheck_Found", day, words.counted("FileCheck_Files", Int(check.problems)))
    }
}

extension Server.FileProblemKind {
    var key: String {
        switch self {
        case .Unreadable: "FileCheck_Unreadable"
        case .CutShort: "FileCheck_CutShort"
        case .ChecksumMismatch: "FileCheck_ChecksumMismatch"
        default: "FileCheck_Damaged"
        }
    }
}

extension AppModel {
    /// Its tracks go with their plays, favorites and playlist entries, which is asked first.
    func askRemove(_ root: Server.LibraryRootInfo) async {
        let id = root.id
        guard let held = try? await link?.read({ bridge, _ in bridge.rootContents(id) }),
              await Dialog.ask(words("Settings_RemoveFolderTitle", String(root.name)),
                               words("Settings_RemoveFolderConfirm", words.counted("Library_Tracks", Int(held.tracks)),
                                     words.counted("Home_Plays", Int(held.plays)), words.counted("Count_Favorites", Int(held.favorites)),
                                     words.counted("Count_PlaylistEntries", Int(held.playlistEntries))),
                               primary: words("Settings_RemoveFolderPrimary"), cancel: words("Reset_Cancel"), safe: true)
        else { return }
        var command = Server.Command()
        (command.kind, command.rootId) = (.RemoveLibraryRoot, id)
        submit(command)
        await reload()
        await readRoots()
        await readPlaylists()
    }
}

// MARK: Playback and the sound

/// Whose settings these are, as each zone and output keeps its own.
private struct ForOutput: View {
    let model: AppModel
    let key: String
    var body: some View { Note(model.words(key, Zones(model.shown, model.words).selectedLabel)) }
}

struct PlaybackSettings: View {
    let model: AppModel

    var body: some View {
        let words = model.words
        ForOutput(model: model, key: "Zone_SettingsFor")
        Note(words("Settings_ApplyNote.Text"))
        Choice(name: words("Settings_Convert.Header"), width: 520,
               value: model.setting(\.convertWhenUnsupported) { $0.convertWhenUnsupported = $1 },
               choices: [(false, words("Convert_Off")), (true, words("Convert_On"))])
        Choice(name: words("Settings_ResampleQuality.Header"), value: model.setting(\.resampleQuality) { $0.resampleQuality = $1 },
               choices: words.qualities)
        Choice(name: words("Settings_ConvertDsd.Header"), width: 520,
               value: model.setting(\.convertDsdWhenUnsupported) { $0.convertDsdWhenUnsupported = $1 },
               choices: [(false, words("Convert_Off")), (true, words("ConvertDsd_On"))])
        Switch(name: words("Settings_Autoplay.Header"),
               text: words(model.settings.autoplay ? "Settings_Autoplay.OnContent" : "Settings_Autoplay.OffContent"),
               on: model.setting(\.autoplay) { $0.autoplay = $1 })
        Switch(name: words("Settings_FolderPlaysOn.Header"),
               text: words(model.settings.folderPlaysOn ? "Settings_FolderPlaysOn.OnContent" : "Settings_FolderPlaysOn.OffContent"),
               on: model.setting(\.folderPlaysOn) { $0.folderPlaysOn = $1 })
    }
}

extension Words {
    var qualities: [(camel.ResampleQuality, String)] {
        [(.Quick, self("Quality_Quick")), (.High, self("Quality_High")), (.VeryHigh, self("Quality_VeryHigh"))]
    }
}

struct VolumeSettings: View {
    let model: AppModel
    let progress: SettingsProgress

    var body: some View {
        let words = model.words, backend = model.settings.backend, gain = model.settings.replayGain
        ForOutput(model: model, key: "Dsp_ForOutput")
        Choice(name: words("Settings_VolumeMode.Header"), value: model.setting(\.volume.mode) { $0.volume.mode = $1 }, choices: modes)
        Note(words(backend == .AirPlay ? "Volume_NoteAirPlay" : backend == .HQPlayer ? "Volume_NoteHQPlayer"
                : backend == .Network ? "Volume_NotePlayer" : "Volume_NoteLocal"), folded: words)
        GroupHeader(words("Settings_ReplayGain.Text"))
        let modes: [(camel.ReplayGainMode, String)] = [(.Off, "Off"), (.Track, "Track"), (.Album, "Album"), (.Auto, "Auto")]
        Choice(name: words("Settings_ReplayGainMode.Header"), width: 240, value: model.setting(\.replayGain.mode) { $0.replayGain.mode = $1 },
               choices: modes.map { ($0.0, words("Settings_ReplayGain\($0.1).Content")) })
        Group {
            HStack(alignment: .top, spacing: 24) {
                NumberField(name: words("Settings_ReplayGainPreamp.Header"),
                            value: model.setting(\.replayGain.preampDb) { $0.replayGain.preampDb = $1 }, range: -15...15, step: 0.5)
                NumberField(name: words("Settings_ReplayGainNoValue.Header"),
                            value: model.setting(\.replayGain.noValuePreampDb) { $0.replayGain.noValuePreampDb = $1 }, range: -15...15, step: 0.5)
            }
            Switch(name: words("Settings_ReplayGainClip.Header"), text: words("Settings_ReplayGainClip.OnContent"),
                   on: model.setting(\.replayGain.preventClipping) { $0.replayGain.preventClipping = $1 })
        }
        .disabled(gain.mode == .Off)
        if !loudness.isEmpty { Note(loudness) }
        Note(words("Settings_ReplayGainNote.Text"), folded: words)
    }

    private var modes: [(camel.VolumeMode, String)] {
        let words = model.words, settings = model.settings
        let fixed = (camel.VolumeMode.Fixed, words("Settings_VolumeFixed.Content")), software = (camel.VolumeMode.Software, words("Volume_ModeSoftware"))
        switch settings.backend {
        case .Network, .AirPlay: return [fixed, (.Player, words("Volume_ModePlayer"))]
        case .HQPlayer: return [fixed, software, (.Player, words("Volume_ModeHQPlayerItem.Content"))]
        default:
            // A device without a level of its own has none to offer.
            let own = model.shown.playback.playerVolume.value != nil || settings.volume.mode == .Player
            return [fixed, software] + (own ? [(.Player, words("Mac_VolumeDevice"))] : [])
        }
    }

    private var loudness: String {
        let words = model.words, done = progress.loudness
        guard done.total > 0 else { return "" }
        var text = words("Loudness_Progress", count(done.analyzed), count(done.total))
        let space = text.hasSuffix("。") ? "" : " "
        if model.settings.replayGain.mode == .Off, done.analyzed < done.total { text += space + words("Loudness_Off") }
        else if done.running { text += space + words("Loudness_Analyzing") }
        return text
    }
}

struct CrossfadeSettings: View {
    let model: AppModel

    var body: some View {
        let words = model.words
        ForOutput(model: model, key: "Zone_SettingsFor")
        Switch(text: words("Settings_CrossfadeSwitch.OnContent"), on: model.setting(\.crossfade.enabled) { $0.crossfade.enabled = $1 })
        NumberField(name: words("Settings_CrossfadeSeconds.Header"), value: model.setting(\.crossfade.seconds) { $0.crossfade.seconds = $1 },
                    range: 1...10, step: 0.5)
            .disabled(!model.settings.crossfade.enabled)
        Note(words("Settings_CrossfadeNote.Text"), folded: words)
    }
}

/// The chain: its order and each of its parts.
struct DspSettings: View {
    let model: AppModel
    @State private var summary = ""
    @State private var impulse = ""
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words, settings = model.settings
        Switch(name: words("Settings_Mono.Header"), text: words("Settings_Mono.OnContent"), on: model.setting(\.mono) { $0.mono = $1 })
        Note(words("Settings_MonoNote.Text"), folded: words)
        ForOutput(model: model, key: "Dsp_ForOutput")
        Note(summary).task(id: Asked(settings: settings, rate: rate)) { await summarize() }

        GroupHeader(words("Settings_DspOrder.Text"))
        let order = Array(Bridge.dspOrder(settings))
        VStack(spacing: 4) {
            ForEach(Array(order.enumerated()), id: \.element) { place, node in
                let name = words(node.key)
                HStack(spacing: 8) {
                    Text("\(place + 1). \(name)").frame(maxWidth: .infinity, alignment: .leading)
                    move(node, .chevronUp, "Dsp_MoveUp", name, down: false, possible: place > 0)
                    move(node, .chevronDown, "Dsp_MoveDown", name, down: true, possible: place < order.count - 1)
                }
            }
        }
        .frame(maxWidth: 360)
        Button(words("Settings_DspRestoreOrder.Content")) { model.change { $0 = Bridge.withDefaultDspOrder($0) } }
            .buttonStyle(FilledButtonStyle()).disabled(Bridge.dspOrderIsDefault(settings))
        Note(words("Settings_DspOrderNote.Text"), folded: words)

        EqEditor(model: model, rate: rate)

        Switch(name: words("Settings_Crossfeed.Header"), text: words("Settings_Crossfeed.OnContent"),
               on: model.setting(\.crossfeed.enabled) { $0.crossfeed.enabled = $1 }).padding(.top, 8)
        let custom = settings.crossfeed.preset == .Custom, crossfeed = camel.crossfeedValues(settings.crossfeed)
        Flow(spacing: 8) {
            Choice(name: words("Settings_CrossfeedPreset.Header"), width: 240, value: model.setting(\.crossfeed.preset) { s, preset in
                // Custom starts from the preset it replaces.
                if preset == .Custom { (s.crossfeed.cutoffHz, s.crossfeed.feedDb) = (crossfeed.first, crossfeed.second) }
                s.crossfeed.preset = preset
            }, choices: [(camel.CrossfeedPreset.Default, "Default"), (.ChuMoy, "Chu Moy"), (.JanMeier, "Jan Meier"),
                         (.Custom, words("Settings_CrossfeedCustom.Content"))])
            NumberField(name: words("Settings_CrossfeedCutoff.Header"),
                        value: model.setting({ _ in Double(crossfeed.first) }) { $0.crossfeed.cutoffHz = UInt32($1) },
                        range: 300...2000).disabled(!custom)
            NumberField(name: words("Settings_CrossfeedFeed.Header"), value: model.setting({ _ in crossfeed.second }) { $0.crossfeed.feedDb = $1 },
                        range: 1...15, step: 0.1).disabled(!custom)
        }
        Note(words("Settings_CrossfeedNote.Text"), folded: words)

        Switch(name: words("Settings_Convolution.Header"), text: words("Settings_Convolution.OnContent"),
               on: model.setting(\.convolution.enabled) { $0.convolution.enabled = $1 }).padding(.top, 8)
            .disabled(settings.convolution.file.empty())
        let file = String(settings.convolution.file)
        HStack(spacing: 8) {
            Button(words("Settings_ConvolutionChoose.Content")) { Task { await chooseImpulse() } }
            Button(words("Settings_ConvolutionRemove.Content")) { model.change { $0.convolution = .init() } }.disabled(file.isEmpty)
        }
        .buttonStyle(FilledButtonStyle())
        Text(file.isEmpty ? words("Convolution_NoFile") : file).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
            .task(id: "\(rate) \(file)") { await readImpulse(file) }
        if !impulse.isEmpty { Note(impulse) }
        Note(words("Settings_ConvolutionNote.Text"), folded: words)
    }

    private func chooseImpulse() async {
        let panel = NSOpenPanel()
        panel.allowedContentTypes = [.wav, .zip]
        guard panel.runModal() == .OK, let file = panel.url?.path(percentEncoded: false), let link = model.link else { return }
        impulse = model.words("Convolution_Loading")
        do {
            let kept = try await link.read { bridge, _ in bridge.keepFile(std.string(file)) } ?? file
            if kept == String(model.settings.convolution.file) { await readImpulse(kept) }
            model.change { ($0.convolution.file, $0.convolution.enabled) = (std.string(kept), true) }
        } catch { impulse = model.words("Convolution_NotSent") }
    }

    private func readImpulse(_ file: String) async {
        let rate = rate
        guard !file.isEmpty, let link = model.link else { return impulse = "" }
        impulse = model.words("Convolution_Loading")
        let about = try? await link.read { bridge, _ in bridge.impulse(std.string(file), rate) }
        if !Task.isCancelled { impulse = about.map { model.words.impulse($0, rate) } ?? model.words("Convolution_Unreadable") }
    }

    private func move(_ node: camel.audio.DspNode, _ icon: Icon, _ key: String, _ name: String, down: Bool, possible: Bool) -> some View {
        Button { model.change { $0 = Bridge.withDspMoved($0, node, down) } } label: {
            icon.text(size: 12).frame(width: 32, height: 32).foregroundStyle(look.color(possible ? .textFillColorPrimary : .textFillColorDisabled))
        }
        .disabled(!possible)
        .buttonStyle(SubtleButtonStyle()).help(model.words(key)).accessibilityLabel("\(model.words(key)), \(name)")
    }

    private var rate: UInt32 { model.shown.playback.output.value?.sampleRate ?? 48000 }

    private struct Asked: Equatable {
        let settings: Server.SettingsDto
        let rate: UInt32
        static func == (a: Asked, b: Asked) -> Bool { a.rate == b.rate && a.settings == b.settings }
    }

    private func summarize() async {
        let asked = Handed(value: model.settings), rate = rate
        let found = await Task.detached { Handed(value: Bridge.dspSummary(asked.value, rate)) }.value.value
        if !Task.isCancelled { summary = model.words(String(found.key), String(format: "%.1f", found.attenuationDb)) }
    }
}

extension Words {
    func impulse(_ about: Bridge.ImpulseAbout, _ rate: UInt32) -> String {
        guard about.problem.empty() else { return self(String(about.problem)) }
        func kilohertz(_ rate: UInt32) -> String { String(format: "%g", Double(rate) / 1000) }
        let layout = about.channels == 1 ? "Convolution_Mono" : about.channels == 2 ? "Convolution_Stereo" : "Convolution_TrueStereo"
        return ([self("Convolution_Info", self(layout), "\(about.frames)", String(format: "%.2f", Double(about.frames) / Double(rate)), kilohertz(rate)),
                 self("Convolution_Rates", about.rates.map(kilohertz).joined(separator: ", "))]
            + (about.convertedFrom > 0 ? [self("Convolution_Converted", kilohertz(about.convertedFrom))] : [])).joined(separator: " ")
    }
}

extension camel.audio.DspNode {
    var key: String {
        switch self {
        case .Eq: "Dsp_NodeEq"
        case .Crossfeed: "Dsp_NodeCrossfeed"
        case .Convolution: "Dsp_NodeConvolution"
        default: "Dsp_NodeMono"
        }
    }
}

// MARK: Status and decoders

struct StatusSettings: View {
    let model: AppModel
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words, playback = model.shown.playback
        if playback.error.value == .DeviceNotFound {
            InfoBar(title: words("Status_NotConnected"), message: String(playback.errorDetail), closeName: "", kind: .failed, closable: false) {}
        }
        ForEach(Array(playback.outputAdjustments.enumerated()), id: \.offset) { _, adjustment in
            InfoBar(title: words("Status_Adjusted"), message: String(adjustment), closeName: "", closable: false) {}
        }
        if let output = playback.output.value {
            let ms = output.sampleRate > 0 ? 1000 * Double(playback.bufferFrames) / Double(output.sampleRate) : 0
            Grid(alignment: .topLeading, horizontalSpacing: 24, verticalSpacing: 8) {
                row("Status_Output.Text", String(camel.audio.describe(output)))
                row("Status_Mode.Text", SignalPath.mode(String(playback.outputMode), words))
                row("Status_Buffer.Text", words("Status_BufferValue", "\(playback.bufferFrames)", String(format: "%.1f", ms)))
                row("Status_Underruns.Text", "\(playback.underruns)")
                row("Status_Details.Text", String(playback.outputDetail).replacing("; ", with: "\n").replacing(", ", with: "\n"))
            }
        } else { Note(words("Status_Idle")) }
    }

    private func row(_ key: String, _ value: String) -> some View {
        GridRow {
            Text(model.words(key)).foregroundStyle(look.color(.textFillColorSecondary))
            Text(value).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
        }
    }
}

struct DecoderSettings: View {
    let model: AppModel

    var body: some View {
        choice("Settings_Decoder.Header", .Flac)
        choice("Settings_WavDecoder.Header", .Wav)
        choice("Settings_AiffDecoder.Header", .Aiff)
    }

    private func choice(_ key: String, _ format: camel.audio.AudioFormat) -> some View {
        Choice(name: model.words(key), value: Binding { Bridge.decoder(model.settings, format) } set: { decoder in
            model.change { $0 = Bridge.withDecoder($0, format, decoder) }
        }, choices: Bridge.decoders(format).map { ($0, String(Bridge.decoderText($0))) })
    }
}

// MARK: Interface

struct InterfaceSettings: View {
    let model: AppModel
    let progress: SettingsProgress
    @Environment(\.look) private var look

    private static let accents = [
        ("#FFFFFF", "White"), ("#0078D4", "Blue"), ("#038387", "Teal"), ("#107C10", "Green"), ("#FFB900", "Gold"),
        ("#F7630C", "Orange"), ("#E81123", "Red"), ("#E3008C", "Pink"), ("#8764B8", "Purple"), ("#767676", "Grey"),
    ]

    var body: some View {
        let words = model.words
        Choice(name: words("Settings_Language.Header"), value: Binding { String(model.settings.language) } set: { language in
            model.change { $0.language = std.string(language) }
        }, choices: [("", words("Lang_System")), ("zh-TW", "繁體中文"), ("en-US", "English")])
        Labelled(name: words("Settings_Theme.Header")) { ThemePicker(model: model).frame(width: 360, alignment: .leading) }
        accent
        Choice(name: words("Settings_CloseAction.Header"), value: model.setting(\.closeAction) { $0.closeAction = $1 },
               choices: [(camel.CloseAction.Tray, words("Close_Tray")), (.Exit, words("Close_Exit"))])
        LoginSettings(words: words)
        Switch(name: words("Settings_AutoUpdate.Header"), text: words("Settings_AutoUpdate.OnContent"),
               on: model.setting(\.checkUpdates) { $0.checkUpdates = $1 })
        Switch(name: words("Settings_ArtistPictures.Header"), text: words("Settings_ArtistPictures.OnContent"),
               on: model.setting { $0.artistPictures == .Allowed } _: { $0.artistPictures = $1 ? .Allowed : .Refused })
        Switch(name: words("Settings_Discord.Header"), text: words("Settings_Discord.OnContent"),
               on: model.setting(\.discord.enabled) { $0.discord.enabled = $1 })
        Switch(text: words("Settings_DiscordCovers.OnContent"), on: model.setting(\.discord.covers) { $0.discord.covers = $1 })
            .disabled(!model.settings.discord.enabled)
        Note(words("Settings_DiscordCoversNote.Text"))
        if !discord.isEmpty { Note(discord) }
        Switch(name: words("Settings_FolderTree.Header"), text: words("Settings_FolderTree.OnContent"),
               on: model.setting(\.folderTree) { $0.folderTree = $1 })
        Switch(text: words("Settings_Waveform.OnContent"), on: model.setting(\.waveform.enabled) { $0.waveform.enabled = $1 })
        Button(words("Settings_Guide.Content")) {
            model.showWindow?()
            model.guideShown = true
        }
        .buttonStyle(FilledButtonStyle())
    }

    /// The Mac's accent, a preset or a color of one's own, taken as it is.
    private var accent: some View {
        let words = model.words, chosen = Bridge.chosenAccent(model.settings).value
        let own = chosen.map { String(ui.accentText($0)) }
        return VStack(alignment: .leading, spacing: 8) {
            Text(words("Settings_AccentHeader.Text"))
            Flow(spacing: 8) {
                ForEach(Self.accents, id: \.0) { hex, name in
                    let here = own == hex, shape = RoundedRectangle(cornerRadius: Corner.control), name = words("Accent_\(name)")
                    Button { choose(hex) } label: { shape.fill(color(hex)).frame(width: 36, height: 36) }
                        .buttonStyle(.plain)
                        .overlay {
                            shape.strokeBorder(look.color(here ? .textFillColorPrimary : .controlStrongStrokeColorDefault), lineWidth: here ? 3 : 1)
                                .allowsHitTesting(false)
                        }
                        .help(name).accessibilityLabel(words(here ? "Accent_PresetChosen" : "Accent_Preset", name))
                }
            }
            HStack(spacing: 8) {
                Button(words("Settings_AccentWindows.Content")) { choose("") }.buttonStyle(FilledButtonStyle()).disabled(own == nil)
                ColorPicker(words("Settings_AccentCustom.Content"), selection: Binding { color(own ?? "") } set: { picked in
                    let part = NSColor(picked).usingColorSpace(.sRGB) ?? .systemBlue
                    func channel(_ value: CGFloat) -> UInt8 { UInt8((min(max(value, 0), 1) * 255).rounded()) }
                    let rgb = ui.Rgb(r: channel(part.redComponent), g: channel(part.greenComponent), b: channel(part.blueComponent))
                    model.changeSoon { $0.accentColor = ui.accentText(rgb) }
                }, supportsOpacity: false)
            }
            Note(own.map { words("Accent_Own", $0) } ?? words("Accent_FollowsWindows"))
        }
    }

    private func choose(_ hex: String) { model.change { $0.accentColor = std.string(hex) } }

    private func color(_ hex: String) -> Color {
        let rgb = Bridge.accent(std.string(hex)).value ?? Look.systemAccent
        return Color(.sRGB, red: Double(rgb.r) / 255, green: Double(rgb.g) / 255, blue: Double(rgb.b) / 255)
    }

    /// Why nothing shows on Discord, or that it does.
    private var discord: String {
        let words = model.words, status = progress.discord
        var parts: [String] = []
        if status.connection == .Connected { parts.append(words("Discord_Connected")) }
        if status.connection == .Searching { parts.append(words("Discord_Searching")) }
        switch status.cover {
        case .Downloading: parts.append(words("Discord_CoverDownloading"))
        case .Starting: parts.append(words("Discord_CoverStarting"))
        case .Ready: parts.append(words("Discord_CoverReady"))
        case .Failed: parts.append(words("Discord_CoverFailed", String(status.coverError)))
        default: break
        }
        return parts.joined(separator: " ")
    }
}

// MARK: Reset and data

struct ResetSettings: View {
    let model: AppModel
    @State private var sizes = Bridge.DataSizes()
    @State private var asked = 0

    var body: some View {
        let words = model.words, folder = String(Bridge.dataFolder())
        GroupHeader(words("Reset_DataHeader.Text"))
        Text(folder).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
        Note(words("Reset_Sizes", size(sizes.library), size(sizes.covers), size(sizes.settings), size(sizes.logs)))
            .task(id: asked) { sizes = await Task.detached { Handed(value: Bridge.dataSizes()) }.value.value }
        HStack(spacing: 8) {
            Button(words("Reset_OpenFolder.Content")) { NSWorkspace.shared.open(URL(filePath: folder, directoryHint: .isDirectory)) }
            // A test keeps the folder it names.
            if ProcessInfo.processInfo.environment["CAMELPLAYER_DATA"] == nil {
                Button(words("Reset_MoveFolder.Content")) { Task { await model.askMoveData() } }
            }
        }
        .buttonStyle(FilledButtonStyle())
        ForEach(Reset.allCases, id: \.self) { reset in
            HStack(spacing: 16) {
                VStack(alignment: .leading, spacing: 2) {
                    Text(words("Reset_\(reset.key)Title.Text")).font(TextStyle.bodyStrong.font)
                    Note(words("Reset_\(reset.key)Text.Text"))
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                Button(words(reset.button)) {
                    Task {
                        await model.ask(reset)
                        asked += 1
                    }
                }
                .buttonStyle(FilledButtonStyle())
                .accessibilityLabel("\(words(reset.button)), \(words("Reset_\(reset.key)Title.Text"))")
            }
        }
    }

    private func size(_ bytes: UInt64) -> String { dataSize(bytes) }
}

/// As Windows writes it.
func dataSize(_ bytes: UInt64) -> String {
    let kb = Double(bytes) / 1024
    return kb >= 1_048_576 ? String(format: "%.1f GB", kb / 1_048_576) : kb >= 1024 ? String(format: "%.1f MB", kb / 1024)
        : String(format: "%.1f KB", kb)
}

enum Reset: CaseIterable {
    case playback, interface, library, covers, statistics, all

    var key: String {
        switch self {
        case .playback: "Playback"
        case .interface: "Interface"
        case .library: "Library"
        case .covers: "Covers"
        case .statistics: "Statistics"
        case .all: "All"
        }
    }

    var button: String {
        switch self {
        case .library: "Reset_RebuildButton.Content"
        case .covers: "Reset_ClearButton.Content"
        case .all: "Reset_AllButton.Content"
        default: "Reset_Button.Content"
        }
    }
}

extension AppModel {
    /// Says what it changes and asks first; everything also asks to be told that the play statistics and playlists go.
    func ask(_ reset: Reset) async {
        let box = reset == .all ? NSButton(checkboxWithTitle: words("Reset_AllAcknowledge"), target: nil, action: nil) : nil
        box?.sizeToFit()
        var enabler: Enabler?
        let yes = await Dialog.ask(
            words("Reset_\(reset.key)Title.Text"), words("Reset_\(reset.key)Confirm"),
            primary: words(reset == .all ? "Reset_AllPrimary" : "Reset_Confirm"), cancel: words("Reset_Cancel"), safe: true, accessory: box
        ) { button in if let box { enabler = Enabler(button, by: box) } }
        withExtendedLifetime(enabler) {}
        guard yes else { return }
        switch reset {
        case .playback: resetPlayback()
        case .interface:
            LoginSettings.turnOff()
            change { $0 = Bridge.interfaceReset($0) }
            UserDefaults.standard.removeObject(forKey: "queueOpen")
        case .library: _ = try? await link?.read { bridge, _ in bridge.rereadLibrary() }
        case .covers: _ = try? await link?.read { bridge, _ in bridge.clearCovers() }
        case .statistics: submit(.ResetAllPlayStatistics)
        case .all:
            guard Bridge.leaveReset() else { return }
            if let domain = Bundle.main.bundleIdentifier { UserDefaults.standard.removePersistentDomain(forName: domain) }
            restart()
        }
    }

    /// The folder is checked, then the move is offered; the next start carries it out before the Server opens the data.
    func askMoveData() async {
        let panel = NSOpenPanel()
        (panel.canChooseDirectories, panel.canChooseFiles, panel.canCreateDirectories) = (true, false, true)
        guard panel.runModal() == .OK, let folder = panel.url?.path(percentEncoded: false) else { return }
        let to = folder.count > 1 && folder.hasSuffix("/") ? String(folder.dropLast()) : folder, now = String(Bridge.dataFolder())
        let (check, bytes) = await Task.detached {
            (Handed(value: Bridge.checkMove(std.string(to))), Bridge.dataSizes().all)
        }.value
        let refused: String? = switch check.value.refusal {
        case .None: nil
        case .Same: "Move_RefusedSame"
        case .Inside: "Move_RefusedInside"
        case .NotEmpty: "Move_RefusedNotEmpty"
        case .NoRoom: "Move_RefusedNoRoom"
        case .Network: "Move_RefusedNetwork"
        default: "Move_RefusedNotWritable"
        }
        if let refused { return await Dialog.tell(words("Move_RefusedTitle"), words(refused, to, dataSize(bytes)), close: words("Move_Close")) }
        let holds = check.value.holdsData
        guard await Dialog.ask(words(holds ? "Move_UseTitle" : "Move_ConfirmTitle"),
                               holds ? words("Move_UseText", to, now) : words("Move_ConfirmText", dataSize(bytes), to, now),
                               primary: words(holds ? "Move_UsePrimary" : "Move_ConfirmPrimary"), cancel: words("Move_Cancel"), safe: true)
        else { return }
        guard Bridge.leaveMove(std.string(to)) else {
            return await Dialog.tell(words("Move_RefusedTitle"), words("Move_NotLeft", now), close: words("Move_Close"))
        }
        Bridge.logLine(std.string("data folder: \(holds ? "using the data in" : "moving to") \(to) at the restart"))
        restart()
    }

    /// Whether it was written, and where; nothing when no file was chosen.
    func saveDiagnostics(paths: Bool) async -> (done: Bool, file: String)? {
        let format = DateFormatter(), panel = NSSavePanel()
        (format.locale, format.dateFormat) = (Locale(identifier: "en_US_POSIX"), "yyyyMMdd-HHmmss")
        (panel.allowedContentTypes, panel.nameFieldStringValue) = ([.zip], "CamelPlayer-diagnostics-\(format.string(from: .now)).zip")
        guard panel.runModal() == .OK, let file = panel.url?.path(percentEncoded: false) else { return nil }
        let version = appVersion
        do {
            _ = try await link?.read { bridge, _ in bridge.writeDiagnostics(std.string(file), paths, std.string(version)) }
            return (true, file)
        } catch {
            Bridge.logLine(std.string("diagnostic bundle: \(error)"))
            return (false, file)
        }
    }
}

/// Keeps a button off until a box is checked.
@MainActor
private final class Enabler: NSObject {
    private let button: NSButton

    init(_ button: NSButton, by box: NSButton) {
        self.button = button
        super.init()
        button.isEnabled = false
        (box.target, box.action) = (self, #selector(changed(_:)))
    }

    @objc private func changed(_ box: NSButton) { button.isEnabled = box.state == .on }
}

// MARK: About

var appVersion: String { Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "" }

struct AboutSettings: View {
    let model: AppModel
    @State private var paths = false
    @State private var busy = false
    @State private var said: (done: Bool, file: String)?
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words
        VStack(alignment: .leading, spacing: 4) {
            Text("CamelPlayer \(appVersion)").font(TextStyle.bodyStrong.font).textSelection(.enabled)
            Text(words("Settings_AboutLicense.Text"))
            Link(words("Settings_AboutGitHub.Content"), destination: URL(string: "https://github.com/pcjustin/CamelPlayer")!)
                .foregroundStyle(look.color(.accentTextFillColorPrimary))
            Note(words("Settings_AboutAirPlay.Text"))
        }
        HStack(spacing: 12) {
            Button(words("Settings_CheckUpdates.Content")) { Task { await model.updates.check(asked: true) } }
                .buttonStyle(FilledButtonStyle()).disabled(model.updates.checking)
            Note(model.updates.checkSaid)
        }
        HStack(spacing: 12) {
            Button(words("Settings_CheckInstall.Content")) { Task { await model.updates.inspect(asked: true) } }
                .buttonStyle(FilledButtonStyle()).disabled(model.updates.inspecting)
            Note(model.updates.installSaid)
        }
        GroupHeader(words("Settings_Diagnostics.Text"))
        Note(words("Settings_DiagnosticsText.Text"))
        Toggle(words("Settings_DiagnosticPaths.Content"), isOn: $paths)
        Button(words("Settings_DiagnosticButton.Content")) {
            Task {
                busy = true
                said = await model.saveDiagnostics(paths: paths) ?? said
                busy = false
            }
        }
        .buttonStyle(FilledButtonStyle()).disabled(busy)
        if let said {
            InfoBar(title: words(said.done ? "Diagnostic_Saved" : "Diagnostic_Failed"), message: said.file,
                    closeName: words("Error_LibraryClose"), kind: said.done ? .done : .failed) { self.said = nil }
        }
    }
}
