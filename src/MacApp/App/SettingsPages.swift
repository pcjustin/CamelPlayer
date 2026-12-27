// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI
import UniformTypeIdentifiers

private func count(_ number: Int64) -> String { number.formatted(.number.locale(Locale(identifier: "en_US"))) }

@MainActor
struct SettingsPages {
    let model: AppModel
    let state: SettingsState
    var words: Words { model.words }
    var settings: Server.SettingsDto { model.settings }
    var zones: Zones { Zones(model.outputsShown, words) }

    func page(_ place: SettingsPlace) -> SettingsPage {
        switch place {
        case .library: library
        case .outputs: outputs
        case .output(let output): self.output(output) ?? outputs
        case .playback: playback
        case .dsp: dsp
        case .replayGain: replayGain
        case .eq: eq
        case .crossfeed: crossfeed
        case .convolution: convolution
        case .interface: interface
        case .hotkeys: hotkeys
        case .connections: connections
        case .about: about
        }
    }

    var every: [(place: SettingsPlace, trail: String, page: SettingsPage)] {
        let steps: [SettingsPlace] = [.replayGain, .eq, .crossfeed, .convolution]
        let rows = zones.outputs.filter(\.selected) + zones.outputs.filter { !$0.selected }
        return SettingsPlace.categories.map { ($0, words($0.title), page($0)) }
            + steps.map { ($0, "\(words(SettingsPlace.dsp.title)) › \(words($0.title))", page($0)) }
            + [(.hotkeys, "\(words(SettingsPlace.interface.title)) › \(words(SettingsPlace.hotkeys.title))", page(.hotkeys))]
            + rows.map { row in
                let place = SettingsPlace.output(EditedOutput(row)), page = page(place)
                return (place, "\(words(SettingsPlace.outputs.title)) › \(page.title)", page)
            }
    }

    func reset(_ title: String, _ note: String, question: String, _ text: String, _ act: @escaping @MainActor () -> Void) -> SettingsGroup {
        SettingsGroup(rows: [SettingsRow(title, note: note).button(words("Reset_Button.Content")) {
            Task {
                if await Dialog.ask(question, text, primary: words("Reset_Button.Content"), cancel: words("Reset_Cancel"), safe: true) { act() }
            }
        }])
    }

    private func reset(_ place: SettingsPlace, _ text: String, _ act: @escaping @MainActor () -> Void) -> SettingsGroup {
        reset(words("Reset_Page", words(place.title)), words(text), question: words("Reset_PageQuestion", words(place.title)), words(text), act)
    }

    func resetOutputs() -> SettingsGroup {
        reset(.outputs, "Reset_OutputsPageText") { model.change { $0 = Bridge.outputsReset($0, model.devices) } }
    }

    func resetConnections() -> SettingsGroup {
        reset(.connections, "Reset_ConnectionsPageText") { model.change { $0 = Bridge.pageReset($0, .Connections) } }
    }

    private func upkeep(_ reset: Reset) -> SettingsRow {
        SettingsRow(words("Reset_\(reset.key)Title.Text"), note: words("Reset_\(reset.key)Text.Text")).button(words(reset.button)) {
            Task {
                await model.ask(reset)
                await state.measure()
            }
        }
    }

    private var library: SettingsPage {
        let anyTime = settings.waveform.anyTime
        let times = stride(from: Int32(0), to: 24 * 60, by: 15).map { ($0, String(format: "%02d:%02d", $0 / 60, $0 % 60)) }
        var groups = [
            SettingsGroup(title: words("Settings_Folders"), rows: model.roots.map(folder), below: AnyView(HStack(spacing: 8) {
                AddFolderButton(model: model)
                Button(words("Settings_ScanNow.Content")) {
                    Task {
                        await model.scan()
                        await state.read(model)
                    }
                }
                .buttonStyle(FilledButtonStyle()).disabled(state.scan.scans > 0)
                if state.scan.scans > 0 {
                    Note(state.scan.finishing == state.scan.scans ? words("Library_Finishing")
                        : words("Library_Scanning", count(state.scan.checked), count(state.scan.found)))
                }
            })),
            SettingsGroup(title: words("Settings_ScanningAnalysis"), rows: [
                SettingsRow(words("Settings_ScanSpeed.Header"), note: words("Settings_ScanSpeedNote.Text"), folds: true)
                    .pick(model.setting(\.scanSpeed) { $0.scanSpeed = $1 }, [
                        (camel.ScanSpeed.Low, words("Settings_ScanSpeedLow.Content")), (.Medium, words("Settings_ScanSpeedMedium.Content")),
                        (.High, words("Settings_ScanSpeedHigh.Content")),
                    ]),
                SettingsRow(words("Settings_Waveform.OnContent")).toggle(model.setting(\.waveform.enabled) { $0.waveform.enabled = $1 }),
                SettingsRow(words("Settings_AnalysisAnyTime.Header"), note: words("Settings_AnalysisNote.Text"), folds: true)
                    .pick(model.setting(\.waveform.anyTime) { $0.waveform.anyTime = $1 },
                          [(true, words("Settings_AnalysisAnyTime.OnContent")), (false, words("Settings_AnalysisAnyTime.OffContent"))]),
                SettingsRow(words("Settings_AnalysisHours"), enabled: !anyTime).with {
                    Choice(name: words("Settings_AnalysisFrom.Header"), value: model.setting(\.waveform.fromMinute) { $0.waveform.fromMinute = $1 },
                           choices: times)
                    Text(verbatim: "–").accessibilityHidden(true)
                    Choice(name: words("Settings_AnalysisTo.Header"), value: model.setting(\.waveform.toMinute) { $0.waveform.toMinute = $1 },
                           choices: times)
                },
            ]),
        ]
        if model.serves("fileCheck") { groups.append(files) }
        groups += [SettingsGroup(title: words("Settings_Upkeep"), rows: [upkeep(.library), upkeep(.covers), upkeep(.statistics)]),
                   reset(.library, "Reset_LibraryPageText") {
                       model.change { $0 = Bridge.pageReset($0, .Library) }
                       if model.serves("fileCheck") { checkMonthly(false) }
                   }]
        return SettingsPage(title: words("Settings_Library.Text"), owner: .controlled, groups: groups)
    }

    private func folder(_ root: Server.LibraryRootInfo) -> SettingsRow {
        let marks = [root.oneAtATime ? words("Settings_OneAtATimeMark") : "", root.online ? "" : words("Settings_FolderOffline")]
            .filter { !$0.isEmpty }.map { " (\($0))" }.joined()
        let remove = words("Settings_RemoveFolder.Content") + "…", oneAtATime = words("Settings_OneAtATime.Header"), name = String(root.name)
        let kept = Handed(value: root)
        return SettingsRow(name + marks, id: "folder \(root.id)", note: String(root.location), words: "\(oneAtATime) \(remove)").with {
            More(words: words, name: name) {
                var entries: [MenuEntry] = []
                if model.serves("oneAtATime") {
                    entries = [
                        MenuEntry(title: oneAtATime, checked: kept.value.oneAtATime) {
                            Task {
                                _ = try? await model.link?.read { [id = kept.value.id, on = !kept.value.oneAtATime] bridge, _ in bridge.setOneAtATime(id, on) }
                                await model.readRoots()
                            }
                        },
                        MenuEntry(title: words("Settings_WhatIsThis")) {
                            Task { await Dialog.tell(oneAtATime, words("Settings_OneAtATimeNote.Text"), close: words("Move_Close")) }
                        },
                        .separator,
                    ]
                }
                return entries + [MenuEntry(title: remove, icon: .delete) { Task { await model.askRemove(kept.value) } }]
            }
        }
    }

    private var files: SettingsGroup {
        let check = state.files, said = checked(check)
        return SettingsGroup(title: words("FileCheck_Header.Text"), rows: [
            SettingsRow(words("FileCheck_Now"), note: words("FileCheck_Note.Text"), folds: true).with {
                VStack(alignment: .trailing, spacing: 6) {
                    HStack(spacing: 8) {
                        Note(said)
                        Button(words(check.running ? "FileCheck_Stop" : "FileCheck_Now")) {
                            let start = !check.running
                            Task {
                                _ = try? await model.link?.read { bridge, _ in bridge.checkFiles(start) }
                                await state.read(model)
                            }
                        }
                        .buttonStyle(FilledButtonStyle())
                    }
                    if check.running {
                        ProgressView(value: check.total > 0 ? Double(check.checked) / Double(check.total) : nil).frame(width: 240)
                            .accessibilityLabel(said)
                    }
                }
            },
            SettingsRow(words("FileCheck_Monthly.Header")).toggle(Binding { check.monthly } set: { checkMonthly($0) }),
        ], content: state.problems.isEmpty ? nil : AnyView(FileProblems(model: model, problems: state.problems)))
    }

    private func checkMonthly(_ on: Bool) {
        Task {
            _ = try? await model.link?.read { bridge, _ in bridge.checkFilesMonthly(on) }
            await state.read(model)
        }
    }

    private func checked(_ check: Server.FileCheckProgress) -> String {
        if check.running { return words("FileCheck_Running", count(check.checked), count(check.total)) }
        if check.completed == 0 { return words("FileCheck_Never") }
        let format = DateFormatter()
        (format.locale, format.dateFormat) = (Locale(identifier: "en_US_POSIX"), "yyyy-MM-dd")
        let day = format.string(from: Date(timeIntervalSince1970: TimeInterval(check.completed)))
        return check.problems == 0 ? words("FileCheck_AllSound", day)
            : words("FileCheck_Found", day, words.counted("FileCheck_Files", Int(check.problems)))
    }

    private var playback: SettingsPage {
        let inUse = zones.outputs.first(where: \.selected).map(EditedOutput.init)
        return SettingsPage(title: words("Settings_Playback.Text"), subtitle: words("Settings_PlaybackNote"), owner: .controlled, groups: [
            SettingsGroup(title: words("Settings_Unsupported"), rows: [
                SettingsRow(words("Settings_Convert.Header"))
                    .pick(model.setting(\.convertWhenUnsupported) { $0.convertWhenUnsupported = $1 },
                          [(false, words("Convert_Off")), (true, words("Convert_On"))]),
                SettingsRow(words("Settings_ConvertDsd.Header"))
                    .pick(model.setting(\.convertDsdWhenUnsupported) { $0.convertDsdWhenUnsupported = $1 },
                          [(false, words("Convert_Off")), (true, words("ConvertDsd_On"))]),
            ]),
            SettingsGroup(title: words("Settings_Queue"), rows: [
                SettingsRow(words("Settings_FolderPlaysOn.Header"))
                    .pick(model.setting(\.folderPlaysOn) { $0.folderPlaysOn = $1 },
                          [(false, words("Settings_FolderPlaysOn.OffContent")), (true, words("Settings_FolderPlaysOn.OnContent"))]),
                SettingsRow(words("Settings_PerOutput"), note: words("Settings_PerOutputNote", zones.selectedLabel)) {
                    state.open(inUse.map(SettingsPlace.output) ?? .outputs)
                },
            ]),
            reset(.playback, "Reset_PlaybackPageText") { model.change { $0 = Bridge.pageReset($0, .Playback) } },
        ])
    }

    private var interface: SettingsPage {
        let own = Bridge.chosenAccent(settings).value.map { String(ui.accentText($0)) }
        let refused = state.login == .requiresApproval
        return SettingsPage(title: words("Settings_Interface.Text"), owner: .this, groups: [
            SettingsGroup(title: words("Settings_Appearance"), rows: [
                SettingsRow(words("Settings_Language.Header")).pick(Binding { String(settings.language) } set: { language in
                    model.change { $0.language = std.string(language) }
                }, [("", words("Lang_System")), ("zh-TW", "繁體中文"), ("en-US", "English")]),
                SettingsRow(words("Settings_Theme.Header")).pick(model.setting(\.theme) { $0.theme = $1 }, [
                    (camel.Theme.System, words("Theme_System")), (.Light, words("Theme_Light")), (.Dark, words("Theme_Dark")),
                    (.Black, words("Theme_Black")),
                ]),
                SettingsRow(words("Settings_AccentHeader.Text"), note: own.map { words("Accent_Own", $0) } ?? words("Accent_FollowsWindows"))
                    .with { AccentPicker(model: model, own: own) },
            ]),
            SettingsGroup(title: words("Settings_Window"), rows: [
                SettingsRow(words("Settings_CloseAction.Header"))
                    .pick(model.setting(\.closeAction) { $0.closeAction = $1 },
                          [(camel.CloseAction.Tray, words("Close_Tray")), (.Exit, words("Close_Exit"))]),
                SettingsRow(words("Settings_StartWithWindows.Header"),
                            note: words(refused ? "Settings_StartWithWindowsDisabled.Text" : state.loginFailed ? "Settings_StartWithWindowsFailed.Text"
                                : "Settings_StartWithWindows.OnContent"), enabled: !refused)
                    .toggle(Binding { state.login == .enabled } set: { state.openAtLogin($0) }),
                SettingsRow(words("Settings_FolderTree.OnContent")).toggle(model.setting(\.folderTree) { $0.folderTree = $1 }),
            ]),
            SettingsGroup(rows: [
                SettingsRow(words("Settings_Hotkeys.Text"), note: words("Settings_HotkeysNote")) { state.open(.hotkeys) },
                SettingsRow(words("Settings_Guide.Content")).button(words("Settings_Open")) {
                    model.showWindow?()
                    model.guideShown = true
                },
            ]),
            reset(.interface, "Reset_InterfacePageText") {
                state.openAtLogin(false)
                model.change { $0 = Bridge.pageReset($0, .Interface) }
                UserDefaults.standard.removeObject(forKey: "queueOpen")
            },
        ])
    }

    private var about: SettingsPage {
        let folder = String(Bridge.dataFolder()), sizes = state.sizes, updates = model.updates
        let license = "\(words("Settings_AboutLicense.Text")) · \(words("Settings_AboutAirPlay.Text"))"
        return SettingsPage(title: words("Settings_AboutMaintenance"), groups: [
            SettingsGroup(owner: .this, rows: [
                SettingsRow("CamelPlayer \(appVersion)", note: license)
                    .button(words("Settings_AboutGitHub.Content")) { NSWorkspace.shared.open(projectPage) },
            ]),
            SettingsGroup(title: words("Settings_AutoUpdate.Header"), owner: .this, rows: [
                SettingsRow(words("Settings_AutoUpdate.OnContent")).toggle(model.setting(\.checkUpdates) { $0.checkUpdates = $1 }),
                SettingsRow(words("Settings_CheckUpdates.Content"), note: updates.checkSaid, enabled: !updates.checking)
                    .button(words("Settings_CheckUpdates.Content")) { Task { await updates.check(asked: true) } },
                SettingsRow(words("Settings_CheckInstall.Content"), note: updates.installSaid.isEmpty ? words("Settings_CheckInstallNote") : updates.installSaid,
                            enabled: !updates.inspecting)
                    .button(words("Settings_CheckInstall.Content")) { Task { await updates.inspect(asked: true) } },
            ]),
            SettingsGroup(title: words("Settings_Diagnostics.Text"), rows: [
                SettingsRow(words("Settings_DiagnosticButton.Content"), note: words("Settings_DiagnosticsText.Text"), folds: true, enabled: !state.collecting)
                    .button(words("Settings_DiagnosticButton.Content")) {
                        Task {
                            state.collecting = true
                            state.collected = await model.saveDiagnostics(paths: state.paths) ?? state.collected
                            state.collecting = false
                        }
                    },
                SettingsRow(words("Settings_DiagnosticPaths.Content")).toggle(Bindable(state).paths),
            ], content: state.collected.map { said in
                AnyView(InfoBar(title: words(said.done ? "Diagnostic_Saved" : "Diagnostic_Failed"), message: said.file,
                                closeName: words("Error_LibraryClose"), kind: said.done ? .done : .failed) { state.collected = nil })
            }),
            SettingsGroup(title: words("Reset_DataHeader.Text"), owner: .this, rows: [
                SettingsRow(folder, note: words("Reset_Sizes", dataSize(sizes.library), dataSize(sizes.covers), dataSize(sizes.settings), dataSize(sizes.logs)),
                            words: words("Reset_MoveFolder.Content")).with {
                    Button(words("Reset_OpenFolder.Content")) { NSWorkspace.shared.open(URL(filePath: folder, directoryHint: .isDirectory)) }
                        .buttonStyle(FilledButtonStyle())
                    if ProcessInfo.processInfo.environment["CAMELPLAYER_DATA"] == nil {
                        Button(words("Reset_MoveFolder.Content")) { Task { await model.askMoveData() } }.buttonStyle(FilledButtonStyle())
                    }
                },
            ]),
            SettingsGroup(owner: .this, rows: [upkeep(.all)]),
        ])
    }
}

extension SettingsState {
    func measure() async { sizes = await Task.detached { Handed(value: Bridge.dataSizes()) }.value.value }
}

struct More: View {
    let words: Words
    let name: String
    let entries: () -> [MenuEntry]

    var body: some View {
        MenuButton(style: SubtleButtonStyle(), entries: entries) { Icon.moreHorizontal.text(size: 14).frame(width: 32, height: 32) }
            .help(words("Output_More")).accessibilityLabel(words("Output_ButtonOn", words("Output_More"), name))
    }
}

private struct FileProblems: View {
    let model: AppModel
    let problems: [Server.FileProblem]
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words
        RowDivider()
        ScrollView {
            LazyVStack(spacing: 0) {
                ForEach(problems, id: \.file) { problem in
                    let path = String(problem.path)
                    HStack(spacing: 12) {
                        VStack(alignment: .leading, spacing: 0) {
                            Text(path).lineLimit(1).truncationMode(.middle).tooltip(path)
                            Text(words(problem.kind.key)).foregroundStyle(look.color(.textFillColorSecondary))
                                .help(Server.firstDamageAt(problem.detail).value.map { words("FileCheck_DamagedAt", clock($0 * 1000)) } ?? "")
                        }
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .accessibilityElement(children: .combine)
                        Button(words("FileDetails_OpenFolder")) { NSWorkspace.shared.activateFileViewerSelecting([URL(filePath: path)]) }
                            .buttonStyle(FilledButtonStyle())
                            .accessibilityLabel("\(words("FileDetails_OpenFolder")), \(path)").disabled(model.elsewhere)
                    }
                    .padding(EdgeInsets(top: 4, leading: 16, bottom: 4, trailing: 16))
                }
            }
        }
        .frame(maxHeight: 300).fixedSize(horizontal: false, vertical: true)
        .accessibilityElement(children: .contain)
        .accessibilityLabel(words("FileCheck_List.AutomationProperties.Name"))
    }
}

private struct AccentPicker: View {
    let model: AppModel
    let own: String?
    @Environment(\.look) private var look

    private static let accents = [
        ("#FFFFFF", "White"), ("#0078D4", "Blue"), ("#038387", "Teal"), ("#107C10", "Green"), ("#FFB900", "Gold"),
        ("#F7630C", "Orange"), ("#E81123", "Red"), ("#E3008C", "Pink"), ("#8764B8", "Purple"), ("#767676", "Grey"),
    ]

    var body: some View {
        let words = model.words
        VStack(alignment: .trailing, spacing: 8) {
            Flow(spacing: 6) {
                ForEach(Self.accents, id: \.0) { hex, name in
                    let here = own == hex, shape = RoundedRectangle(cornerRadius: Corner.control), name = words("Accent_\(name)")
                    Button { choose(hex) } label: { shape.fill(color(hex)).frame(width: 28, height: 28) }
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
        }
    }

    private func choose(_ hex: String) { model.change { $0.accentColor = std.string(hex) } }

    private func color(_ hex: String) -> Color {
        let rgb = Bridge.accent(std.string(hex)).value ?? Look.systemAccent
        return Color(.sRGB, red: Double(rgb.r) / 255, green: Double(rgb.g) / 255, blue: Double(rgb.b) / 255)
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

extension Words {
    var qualities: [(camel.ResampleQuality, String)] {
        [(.Quick, self("Quality_Quick")), (.High, self("Quality_High")), (.VeryHigh, self("Quality_VeryHigh"))]
    }
}

func dataSize(_ bytes: UInt64) -> String {
    let kb = Double(bytes) / 1024
    return kb >= 1_048_576 ? String(format: "%.1f GB", kb / 1_048_576) : kb >= 1024 ? String(format: "%.1f MB", kb / 1024)
        : String(format: "%.1f KB", kb)
}

enum Reset {
    case library, covers, statistics, all

    var key: String {
        switch self {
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
        case .statistics: "Reset_Button.Content"
        case .all: "Reset_AllButton.Content"
        }
    }
}

extension AppModel {
    func ask(_ reset: Reset) async {
        let box = reset == .all ? NSButton(checkboxWithTitle: words("Reset_AllAcknowledge"), target: nil, action: nil) : nil
        box?.sizeToFit()
        var enabler: Enabler?
        let yes = await Dialog.ask(
            words("Reset_\(reset.key)Question"), words("Reset_\(reset.key)Confirm"),
            primary: words(reset == .all ? "Reset_AllPrimary" : reset.button), cancel: words("Reset_Cancel"), safe: true, accessory: box
        ) { button in if let box { enabler = Enabler(button, by: box) } }
        withExtendedLifetime(enabler) {}
        guard yes else { return }
        switch reset {
        case .library: _ = try? await link?.read { bridge, _ in bridge.rereadLibrary() }
        case .covers: _ = try? await link?.read { bridge, _ in bridge.clearCovers() }
        case .statistics: submit(.ResetAllPlayStatistics)
        case .all:
            guard Bridge.leaveReset() else { return }
            if let domain = Bundle.main.bundleIdentifier { UserDefaults.standard.removePersistentDomain(forName: domain) }
            restart()
        }
    }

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

    func saveDiagnostics(paths: Bool) async -> (done: Bool, file: String)? {
        let format = DateFormatter(), panel = NSSavePanel()
        (format.locale, format.dateFormat) = (Locale(identifier: "en_US_POSIX"), "yyyyMMdd-HHmmss")
        (panel.allowedContentTypes, panel.nameFieldStringValue) = ([.zip], "CamelPlayer-diagnostics-\(format.string(from: .now)).zip")
        guard panel.runModal() == .OK, let file = panel.url?.path(percentEncoded: false) else { return nil }
        let version = appVersion
        do {
            _ = try await link?.read { bridge, _ in bridge.writeDiagnostics(std.string(file), paths, std.string(version)) }
            return (true, elsewhere ? "\(file)\n\(Bridge.ownDiagnostics(std.string(file)))" : file)
        } catch {
            Bridge.logLine(std.string("diagnostic bundle: \(error)"))
            return (false, file)
        }
    }
}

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

let projectPage = URL(string: "https://github.com/pcjustin/CamelPlayer")!

var appVersion: String { Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "" }
