// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import SwiftUI

/// A file's tags as they are written in it, beside what the library shows, and what its sound is.
struct DetailSection: Equatable {
    struct Line: Equatable {
        let name, value: String
        /// What the library shows instead.
        var library: String?
    }

    let heading: String
    let lines: [Line]
}

@MainActor
@Observable
final class FileDetailsWindow {
    private(set) var title = ""
    private(set) var details: Handed<Server.FileDetails>?
    @ObservationIgnored private var window: NSWindow?
    @ObservationIgnored private var asked = 0

    func show(_ path: String, _ title: String, _ model: AppModel) {
        guard !path.isEmpty, let link = model.link else { return }
        (self.title, details) = (title, nil)
        asked += 1
        let asked = asked
        Task {
            var found = Server.FileDetails()
            do { found = try await link.read { bridge, _ in bridge.fileDetails(std.string(path)) } } catch {
                (found.path, found.problem, found.reason) = (std.string(path), .Unreadable, std.string(error.localizedDescription))
            }
            if asked == self.asked { details = Handed(value: found) }
        }
        let window = window ?? make(model)
        window.title = model.words("FileDetails_Title")
        window.makeKeyAndOrderFront(nil)
    }

    private func make(_ model: AppModel) -> NSWindow {
        let made = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 680, height: 780),
                            styleMask: [.titled, .closable, .miniaturizable, .resizable], backing: .buffered, defer: true)
        made.isReleasedWhenClosed = false
        made.isRestorable = false
        made.contentViewController = NSHostingController(rootView: FileDetailsView(model: model, window: self))
        made.setContentSize(NSSize(width: 680, height: 780))
        // Beside the main window where there is room, else over its right side; the screen's edges are kept by AppKit.
        if let main = model.window, let screen = main.screen?.visibleFrame {
            let right = main.frame.maxX + made.frame.width <= screen.maxX ? main.frame.maxX : min(main.frame.maxX, screen.maxX) - made.frame.width - 16
            made.setFrameTopLeftPoint(NSPoint(x: max(screen.minX, right), y: main.frame.maxY - 48))
        }
        window = made
        return made
    }
}

private struct FileDetailsView: View {
    let model: AppModel
    let window: FileDetailsWindow

    var body: some View {
        let words = model.words, look = model.look
        ScrollView {
            VStack(alignment: .leading, spacing: 12) {
                Text(window.title).font(TextStyle.subtitle.font).accessibilityAddTraits(.isHeader)
                if let details = window.details?.value { read(details) } else {
                    HStack(spacing: 12) {
                        ProgressView().controlSize(.small)
                        Text(words("FileDetails_Reading"))
                    }
                }
            }
            .textSelection(.enabled)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(24)
        }
        .frame(minWidth: 420, minHeight: 320)
        .background(look.color(.solidBackgroundFillColorBase))
        .font(TextStyle.body.font)
        .foregroundStyle(look.color(.textFillColorPrimary))
        .tint(look.color(.accentFillColorDefault))
        .environment(\.look, look)
    }

    @ViewBuilder private func read(_ details: Server.FileDetails) -> some View {
        let words = model.words, path = String(details.path)
        HStack(alignment: .top, spacing: 12) {
            Text(path).frame(maxWidth: .infinity, alignment: .leading)
            Button {
                let file = URL(filePath: path)
                if FileManager.default.fileExists(atPath: path) { NSWorkspace.shared.activateFileViewerSelecting([file]) }
                else { NSWorkspace.shared.open(file.deletingLastPathComponent()) }
            } label: { IconLabel(icon: .folderOpen, text: words("FileDetails_OpenFolder")) }
                .buttonStyle(FilledButtonStyle()).disabled(!details.folderPresent || model.elsewhere)
        }
        if model.elsewhere { Note(words("FileDetails_OnServer", String(model.settings.controlled.name))) }
        if details.problem != .None {
            InfoBar(title: details.problem == .Missing ? words("FileDetails_Missing") : words("FileDetails_Unreadable", words(String(Bridge.causeKey(details.cause)))),
                    message: "", closeName: "", closable: false) {}
        } else if details.sections.empty() { Text(words("FileDetails_NoTags")) }
        ForEach(Array(words.sections(details).enumerated()), id: \.offset) { _, section in SectionCard(section: section, words: words) }
    }
}

private struct SectionCard: View {
    let section: DetailSection
    let words: Words
    @Environment(\.look) private var look

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(section.heading).font(TextStyle.bodyStrong.font).accessibilityAddTraits(.isHeader)
            VStack(alignment: .leading, spacing: 8) {
                ForEach(Array(section.lines.enumerated()), id: \.offset) { _, line in
                    Halves {
                        Text(line.name).foregroundStyle(look.color(.textFillColorSecondary))
                        VStack(alignment: .leading, spacing: 2) {
                            Text(line.value)
                            if let library = line.library {
                                HStack(alignment: .firstTextBaseline, spacing: 6) {
                                    Icon.warning.text(size: 12).foregroundStyle(look.color(.systemFillColorCaution)).accessibilityHidden(true)
                                    Text(words("FileDetails_InLibrary", library)).foregroundStyle(look.color(.textFillColorSecondary))
                                }
                            }
                        }
                    }
                    // Combined, texts that can be selected have no words.
                    .accessibilityElement(children: .ignore).accessibilityAddTraits(.isStaticText)
                    .accessibilityLabel([line.name, line.value, line.library.map { words("FileDetails_InLibrary", $0) } ?? ""]
                        .filter { !$0.isEmpty }.joined(separator: ", "))
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(EdgeInsets(top: 12, leading: 16, bottom: 12, trailing: 16))
            .background(look.color(.cardBackgroundFillColorDefault), in: RoundedRectangle(cornerRadius: 8))
            .overlay { RoundedRectangle(cornerRadius: 8).strokeBorder(look.color(.cardStrokeColorDefault)) }
        }
    }

    /// A name and its value, two to three.
    private struct Halves: Layout {
        private static let gap: CGFloat = 16

        private func widths(_ width: CGFloat) -> [CGFloat] {
            let room = max(0, width - Self.gap)
            return [room * 2 / 5, room * 3 / 5]
        }

        func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
            let width = proposal.replacingUnspecifiedDimensions(by: CGSize(width: 600, height: 0)).width
            let heights = zip(subviews, widths(width)).map { $0.sizeThatFits(ProposedViewSize(width: $1, height: nil)).height }
            return CGSize(width: width, height: heights.max() ?? 0)
        }

        func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
            var x = bounds.minX
            for (view, width) in zip(subviews, widths(bounds.width)) {
                view.place(at: CGPoint(x: x, y: bounds.minY), proposal: ProposedViewSize(width: width, height: nil))
                x += width + Self.gap
            }
        }
    }
}

extension Words {
    /// The field's name with the tag's own key, or the key alone when the field has no name.
    func fieldName(_ field: String, _ key: String, withKey: Bool = true) -> String {
        let parts = field.split(separator: ":", maxSplits: 1, omittingEmptySubsequences: false).map(String.init)
        let resource = "FileField_" + (parts.first ?? "")
        var name = field.isEmpty ? "" : self(resource)
        if name.isEmpty || name == resource { return key }
        if parts.count > 1 { name += " · " + parts[1] }
        return withKey ? "\(name) (\(key))" : name
    }

    func sections(_ d: Server.FileDetails) -> [DetailSection] {
        func value(_ tag: Server.FileTag) -> String { tag.values.map { String($0) }.joined(separator: "\n") }
        var sections = d.sections.map { section in
            DetailSection(heading: String(section.format), lines: section.tags.map { tag in
                let library = tag.library.value.map { $0.empty() ? self("FileDetails_None") : String($0) }
                return .init(name: fieldName(String(tag.field), String(tag.key)), value: value(tag), library: library)
            })
        }
        if !d.library.empty() {
            sections.append(DetailSection(heading: self("FileDetails_Library"), lines: d.library.map {
                .init(name: fieldName(String($0.field), String($0.key), withKey: false), value: value($0))
            }))
        }
        let technical = technical(d)
        if !technical.isEmpty { sections.append(DetailSection(heading: self("FileDetails_Technical"), lines: technical)) }
        return sections
    }

    private func technical(_ d: Server.FileDetails) -> [DetailSection.Line] {
        func grouped(_ number: some BinaryInteger) -> String { Int(number).formatted(.number.locale(Locale(identifier: "en_US"))) }
        var lines: [DetailSection.Line] = []
        func add(_ key: String, _ value: String) { lines.append(.init(name: self(key), value: value)) }
        if !d.format.empty() { add("FileDetails_Format", String(d.format)) }
        if d.sampleRate > 0 {
            add("FileDetails_SampleRate", String(d.format) == "DSD"
                ? String(format: "%.4g MHz (DSD%u)", Double(d.sampleRate) / 1e6, d.sampleRate / 44100)
                : String(format: "%.4g kHz", Double(d.sampleRate) / 1000))
        }
        if d.bitsPerSample > 0 { add("FileDetails_BitDepth", "\(d.bitsPerSample)-bit") }
        if d.channels > 0 { add("FileDetails_Channels", "\(d.channels)") }
        if d.lengthMs > 0 { add("FileDetails_Length", clock(Int64(d.lengthMs))) }
        if d.frames > 0 { add("FileDetails_Frames", grouped(d.frames)) }
        if d.bitrateKbps > 0 { add("FileDetails_Bitrate", grouped(d.bitrateKbps) + " kbps") }
        if let size = d.size.value {
            let mb = Double(size) / 1_048_576
            let amount = mb >= 1 ? String(format: "%.1f MB", mb) : String(format: "%.1f KB", Double(size) / 1024)
            add("FileDetails_Size", "\(amount) (\(self("FileDetails_Bytes", grouped(size))))")
        }
        if let modified = d.modified.value {
            let format = DateFormatter()
            (format.locale, format.dateFormat) = (Locale(identifier: "en_US_POSIX"), "yyyy-MM-dd HH:mm:ss")
            add("FileDetails_Modified", format.string(from: Date(timeIntervalSince1970: TimeInterval(modified))))
        }
        for (prefix, gains) in [("FileField_REPLAYGAIN", [d.trackGain, d.trackPeak, d.albumGain, d.albumPeak]),
                                ("FileDetails_Analysis", [d.analysisTrackGain, d.analysisTrackPeak, d.analysisAlbumGain, d.analysisAlbumPeak])] {
            let names = prefix == "FileDetails_Analysis" ? ["TrackGain", "TrackPeak", "AlbumGain", "AlbumPeak"]
                : ["_TRACK_GAIN", "_TRACK_PEAK", "_ALBUM_GAIN", "_ALBUM_PEAK"]
            for (index, gain) in gains.enumerated() {
                if let value = gain.value { add(prefix + names[index], String(format: index % 2 == 1 ? "%.6f" : "%+.2f dB", value)) }
            }
        }
        return lines
    }
}

extension AppModel {
    /// Of the row a menu was opened on.
    func detailsEntries(_ row: Row) -> [MenuEntry] {
        [.separator, MenuEntry(title: words("Library_MenuFileDetails"), icon: .info, key: "i") { self.showDetails(row) }]
    }

    func showDetails(_ row: Row) { fileDetails.show(row.value, row.title, self) }
}
