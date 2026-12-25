// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import SwiftUI

/// The updates from GitHub and the check of the app's own files (docs/Plan.md §8.6): the line over the page, and what the
/// About card says.
@MainActor
@Observable
final class Updates {
    struct Line {
        var kind = InfoBar.Kind.told
        var title: String
        var message = ""
        /// Of a download; -1 until its size is known.
        var percent: Int?
        var closable = true
        var actions: [(title: String, act: () -> Void)] = []
    }

    private(set) var line: Line?
    private(set) var checkSaid = ""
    private(set) var checking = false
    private(set) var installSaid = ""
    private(set) var inspecting = false

    @ObservationIgnored private unowned let model: AppModel
    @ObservationIgnored private var release: Server.update.Release?
    @ObservationIgnored private var prepared: Server.update.Prepared?
    @ObservationIgnored private var damage: Server.update.InstallCheck?
    @ObservationIgnored private var fetching = false
    @ObservationIgnored private var daily: Task<Void, Never>?

    init(_ model: AppModel) { self.model = model }

    private var words: Words { model.words }

    /// Once the Server has opened the data, which is what the updater waits for after an update.
    func start() {
        guard daily == nil else { return }
        showResult(installedOnly: false)
        daily = Task {
            await inspect(asked: false)
            // Until the start's own work has settled.
            var wait = Duration.seconds(10)
            while (try? await Task.sleep(for: wait)) != nil {
                if model.settings.checkUpdates {
                    await check(asked: false)
                } else {
                    _ = try? await ServerLink.answer { _ in Bridge.cleanDownload() }
                }
                wait = .seconds(24 * 3600)
            }
        }
    }

    /// This version runs, though the computer it controls does not answer; any other result waits for one that does.
    func startedAlone() { showResult(installedOnly: true) }

    func close() { line = nil }

    // MARK: Updating

    /// A check not asked for passes over a version skipped, and says nothing of a failure.
    func check(asked: Bool) async {
        // What a check finds would take the place of the release downloaded.
        if fetching || prepared != nil {
            if asked, let release { checkSaid = words("Update_Found", String(release.version)) }
            return offer()
        }
        if checking { return }
        checking = true
        defer { checking = false }
        if asked { checkSaid = words("Update_Checking") }
        do {
            let found = try await ServerLink.answer { _ in Bridge.newerRelease() }
            if asked { checkSaid = found.map { words("Update_Found", String($0.version)) } ?? words("Update_UpToDate") }
            guard let found, asked || found.version != model.settings.skippedVersion else { return }
            release = found
            offer()
        } catch {
            if asked { checkSaid = words("Update_CheckFailed", words.why(error)) }
        }
    }

    private func offer() {
        guard let release, damage == nil, !fetching else { return }
        var actions = [(title: words(prepared == nil ? "Update_Install" : "Update_Restart"), act: { [self] in install() })]
        if !release.notes.empty() {
            actions.append((words("Update_Notes.Content"), { [self] in
                Task {
                    let version = String(release.version)
                    await Dialog.read(words("Update_NotesTitle", version), releaseNotes(String(release.notes), version, words),
                                      close: words("Update_Close"))
                }
            }))
        }
        actions.append((words("Update_Skip.Content"), { [self] in
            model.change { $0.skippedVersion = release.version }
            line = nil
        }))
        line = Line(title: words(prepared == nil ? "Update_AvailableTitle" : "Update_ReadyTitle", String(release.version)),
                    message: words("Update_AvailableText", appVersion), actions: actions)
    }

    private func install() {
        guard let release, mayReplace() else { return }
        Task {
            do {
                let files = if let prepared { prepared } else {
                    try await fetch(release) { [self] in words("Update_Downloading", String(release.version), $0) }
                }
                prepared = files
                offer()
                await restart(release, files)
            } catch {
                offer()
                guard error as? ServerFault != .cancelled else { return }
                fail(words("Update_DownloadFailedTitle"), words.why(error))
                line?.actions[0].title = words("Update_Retry")
            }
        }
    }

    /// The line as it is, with what went wrong in place of what it says.
    private func fail(_ title: String, _ message: String? = nil) {
        line?.kind = .failed
        line?.title = title
        if let message { line?.message = message }
    }

    private func mayReplace() -> Bool {
        if Bridge.mayReplaceApp() { return true }
        line = Line(kind: .failed, title: words("Mac_UpdatePlaceTitle"), message: words("Mac_UpdatePlaceText"))
        return false
    }

    /// Downloads the release with its progress in the line, then checks and unpacks it.
    private func fetch(_ release: Server.update.Release, kind: InfoBar.Kind = .told,
                       title: @escaping (String) -> String) async throws -> Server.update.Prepared {
        let download = Handed(value: Bridge.Download()), asked = Handed(value: release)
        fetching = true
        let watching = Task {
            while !Task.isCancelled {
                let percent = Int(download.value.percent())
                line = Line(kind: kind, title: title(percent < 0 ? "" : "\(percent)%"), percent: percent, closable: false,
                            actions: [(words("Update_Cancel.Content"), { download.value.cancel() })])
                try? await Task.sleep(for: .milliseconds(200))
            }
        }
        defer {
            watching.cancel()
            fetching = false
        }
        return try await ServerLink.answer { _ in download.value.run(asked.value) }
    }

    /// Hands the files to the updater and quits as usual, so the queue and the position are kept. This version's own files
    /// repair it.
    private func restart(_ release: Server.update.Release, _ files: Server.update.Prepared) async {
        let version = String(release.version), repair = version == appVersion
        if !model.zonesStopping.isEmpty {
            guard await Dialog.ask(words(repair ? "Repair_ConfirmTitle" : "Update_ConfirmTitle"),
                                   repair ? words("Repair_ConfirmText") : words("Update_ConfirmText", version),
                                   primary: words(repair ? "Repair_ConfirmPrimary" : "Update_ConfirmPrimary"),
                                   cancel: words("Update_ConfirmCancel")) else { return repair ? offerRepair() : () }
        }
        let started = Bridge.startUpdater(release, files)
        if started.fault.kind != .None {
            prepared = nil
            repair ? offerRepair() : offer()
            return fail(words("Update_StartFailed", words(String(started.fault.why))))
        }
        model.quit()
    }

    /// What the updater left to be told after it ran.
    private func showResult(installedOnly: Bool) {
        guard let result = Bridge.updateResult(installedOnly).value else { return }
        let version = String(result.version), repair = version == appVersion
        switch result.kind {
        case .Installed where result.previous == result.version:
            line = Line(kind: .done, title: words("Repair_DoneTitle"), message: words("Repair_DoneText"))
        case .Installed:
            Task {
                await Dialog.read(words("Update_InstalledTitle", version),
                                  releaseNotes(String(Bridge.changesSince(result.previous)), version, words), close: words("Update_Close"))
            }
        case .Cancelled:
            line = Line(kind: .warning, title: repair ? words("Repair_CancelledTitle") : words("Update_CancelledTitle", version),
                        message: words("Update_CancelledText"))
        default:
            if repair {
                line = Line(kind: .warning, title: words("Repair_FailedTitle"), message: words("Repair_FailedText"),
                            actions: [(words("Update_Retry"), { [self] in repairApp() })])
                return
            }
            // Only a version that did not start is skipped.
            let undone = result.kind == .Undone
            if !undone { model.change { $0.skippedVersion = result.version } }
            line = Line(kind: .warning, title: words("Update_FailedTitle", version),
                        message: words(undone ? "Update_UndoneText" : "Update_FailedText", version))
        }
    }

    // MARK: The installation

    /// A version gets one full check at its first start and later ones by size; one asked for is always full.
    func inspect(asked: Bool) async {
        if inspecting { return }
        inspecting = true
        defer { inspecting = false }
        if asked { installSaid = words("Install_Checking") }
        do {
            let check = try await ServerLink.answer { _ in Bridge.checkInstallation(asked) }
            let wrong = check.map { $0.missing.count + $0.damaged.count } ?? 0
            if asked {
                installSaid = check == nil ? words("Install_NoManifest")
                    : wrong == 0 ? words("Install_Intact", "\(check!.files)") : words.counted("Install_Problems", wrong)
            }
            damage = wrong == 0 ? nil : check
            // What a repair came to is left to be read.
            if damage != nil, asked || line == nil { offerRepair() }
        } catch {
            if asked { installSaid = words("Install_CheckFailed", words.why(error)) }
        }
    }

    private func offerRepair() {
        guard let damage, !fetching else { return }
        let files = damage.missing.count + damage.damaged.count
        line = Line(
            kind: .warning, title: words("Repair_Title"), message: words(files == 1 ? "Repair_Text_One" : "Repair_Text", "\(files)", appVersion),
            closable: false,
            actions: [
                (words("Repair_Install"), { [self] in repairApp() }),
                (words("Repair_Details.Content"), { [self] in
                    let lines = Bridge.fileLines(damage, std.string(words("Repair_Missing")), std.string(words("Repair_Damaged")))
                    let text = NSAttributedString(string: String(lines), attributes: [
                        .font: NSFont.systemFont(ofSize: NSFont.systemFontSize), .foregroundColor: NSColor.labelColor,
                    ])
                    Task { await Dialog.read(words("Repair_DetailsTitle"), text, close: words("Update_Close")) }
                }),
                (words("Repair_Skip.Content"), { [self] in
                    (line, self.damage) = (nil, nil)
                    offer()
                }),
            ])
    }

    /// Downloads this version again and installs it as an update. When GitHub no longer has it, a newer one is offered,
    /// which replaces the files as well.
    private func repairApp() {
        guard mayReplace() else { return }
        line = Line(kind: .warning, title: words("Repair_Finding"), percent: -1, closable: false)
        Task {
            do {
                if let same = try await ServerLink.answer({ _ in Bridge.sameRelease() }) {
                    let files = try await fetch(same, kind: .warning) { [self] in words("Repair_Downloading", $0) }
                    return await restart(same, files)
                }
                if let newer = try await ServerLink.answer({ _ in Bridge.newerRelease() }) {
                    (release, prepared, damage) = (newer, nil, nil)
                    offer()
                    line?.message = words("Repair_UseUpdate")
                    return
                }
                failRepair(words("Repair_GoneTitle"), words("Repair_GoneText"))
            } catch ServerFault.cancelled {
                line = nil
                offerRepair()
            } catch { failRepair(words("Repair_DownloadFailedTitle"), words.why(error)) }
        }
    }

    private func failRepair(_ title: String, _ message: String) {
        line = Line(kind: .failed, title: title, message: message, actions: [(words("Update_Retry"), { [self] in repairApp() })])
    }
}

/// A release's notes, which are in English alone, with their Markdown applied, after a link to the release.
func releaseNotes(_ markdown: String, _ version: String, _ words: Words) -> NSAttributedString {
    let size = NSFont.systemFontSize, plain = NSFont.systemFont(ofSize: size), bold = NSFont.boldSystemFont(ofSize: size)
    let release = URL(string: "https://github.com/pcjustin/CamelPlayer/releases/tag/v\(version)")
    let text = NSMutableAttributedString(string: words("Update_NotesLink"), attributes: release.map { [.link: $0, .font: plain] } ?? [.font: plain])
    let hanging = NSMutableParagraphStyle()
    (hanging.headIndent, hanging.tabStops) = (14, [NSTextTab(textAlignment: .left, location: 14)])
    func add(_ part: String, _ font: NSFont, _ item: Bool = false) {
        var attributes: [NSAttributedString.Key: Any] = [.font: font, .foregroundColor: NSColor.labelColor]
        if item { attributes[.paragraphStyle] = hanging }
        text.append(NSAttributedString(string: part, attributes: attributes))
    }
    add("\n", plain)
    for line in markdown.split(omittingEmptySubsequences: false, whereSeparator: \.isNewline) {
        let item = line.hasPrefix("- ")
        // changelogSince leaves the version alone on its line.
        let heading = line.hasPrefix("#") || line.wholeMatch(of: /\d+\.\d+\.\d+/) != nil
        let source = String(item ? line.dropFirst(2) : heading ? line.drop { $0 == "#" || $0 == " " } : line)
        add(item ? "\n•\t" : "\n", plain, item)
        let parsed = (try? AttributedString(markdown: source, options: .init(interpretedSyntax: .inlineOnlyPreservingWhitespace)))
            ?? AttributedString(source)
        for run in parsed.runs {
            let intent = run.inlinePresentationIntent ?? []
            let font = intent.contains(.code) ? NSFont.monospacedSystemFont(ofSize: size - 1, weight: .regular)
                : heading || intent.contains(.stronglyEmphasized) ? bold : plain
            add(String(parsed[run.range].characters), font, item)
        }
    }
    return text
}
