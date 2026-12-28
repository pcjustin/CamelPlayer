// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI

struct MainView: View {
    let model: AppModel
    @State private var chosen: Int?
    @State private var narrow = false
    @State private var barHeight: CGFloat = 0
    @AppStorage("queueOpen") private var queueOpen = false
    static let titleBar: CGFloat = 48

    var body: some View {
        VStack(spacing: 0) {
            if model.nowPlaying != .FullScreen {
                TitleBar(model: model, chosen: $chosen).background(TitleBarHeight(height: Self.titleBar))
            }
            if !model.movingTo.isEmpty {
                InfoBar(title: model.words("Move_Progress"), message: model.movingTo, closeName: "", kind: .told, closable: false) {}
            }
            if !model.recovery.isEmpty {
                InfoBar(title: model.words("Recovery_Title"), message: model.recovery,
                        closeName: model.words("Error_LibraryClose"), close: model.closeRecovery)
            }
            if let lost = model.computers.lost {
                InfoBar(title: lost.title, message: lost.text, closeName: "", actions: model.computers.remedy, closable: false) {}
            }
            if let said = model.computers.said {
                InfoBar(title: "", message: said, closeName: model.words("Error_LibraryClose"), kind: .told) { model.computers.said = nil }
            }
            if let line = model.updates.line {
                InfoBar(title: line.title, message: line.message, closeName: model.words("Error_LibraryClose"), kind: line.kind,
                        percent: line.percent, actions: line.actions, closable: line.closable, close: model.updates.close)
            }
            if let notice = model.notice {
                InfoBar(title: notice.title, message: notice.message, closeName: model.words("Error_LibraryClose"),
                        kind: notice.kind == .done ? .done : notice.kind == .warning ? .warning : .failed,
                        actions: actions(notice)) { model.notice = nil }
            }
            HStack(spacing: 0) {
                NavigationPane(model: model).focusSection()
                page.focusSection()
                if queueOpen { QueuePanel(model: model) { queueOpen = false }.focusSection() }
            }
            .focusSection()
            .disabled(model.nowPlaying != .Closed).accessibilityHidden(model.nowPlaying != .Closed)
            .overlay {
                if model.nowPlaying != .Closed {
                    NowPlayingView(model: model) {
                        model.showNowPlaying(.Closed)
                        queueOpen = true
                    }
                }
            }
            .onGeometryChange(for: Bool.self) { $0.size.width < 1200 } action: { narrow = $0 }
            .onChange(of: queueOpen && narrow, initial: true) { was, compact in if was != compact || compact { model.paneOpen = !compact } }
            .environment(\.barRoom, Glass.offered ? barHeight + 2 * Glass.gap : 0)
            .contentMargins(.bottom, Glass.offered ? barHeight + 2 * Glass.gap : 0)
            .overlay(alignment: .bottom) {
                if Glass.offered {
                    bar.onGeometryChange(for: CGFloat.self) { $0.size.height } action: { barHeight = $0 }.padding(Glass.gap)
                        .background(alignment: .bottom) {
                            if model.nowPlaying == .Closed {
                                let base = model.look.color(.solidBackgroundFillColorBase)
                                LinearGradient(colors: [base.opacity(0), base], startPoint: .top, endPoint: .bottom)
                                    .frame(height: 3 * Glass.gap).allowsHitTesting(false)
                            }
                        }
                }
            }
            if !Glass.offered { bar }
        }
        .onContinuousHover { if case .active = $0, model.nowPlaying == .FullScreen { model.stirs += 1 } }
        .onReceive(NotificationCenter.default.publisher(for: NSWindow.willExitFullScreenNotification)) {
            if $0.object as? NSWindow === model.window, model.nowPlaying == .FullScreen { model.nowPlaying = .Open }
        }
        .overlay(alignment: .top) {
            if !model.suggestions.isEmpty {
                SuggestionList(model: model, chosen: $chosen)
                    .frame(width: MainWindowSize.SearchBox.width)
                    .padding(.top, 42)
            }
        }
        .background {
            if model.look.theme == .black {
                Color.black
            } else {
                Backdrop().overlay(model.look.color(.solidBackgroundFillColorBase).opacity(0.8))
            }
        }
        .background { if Bridge.measuring() { FrameMeter() } }
        .frame(minWidth: 860, minHeight: 600)
        .ignoresSafeArea()
        .font(TextStyle.body.font)
        .foregroundStyle(model.look.color(.textFillColorPrimary))
        .tint(model.look.color(.accentFillColorDefault))
        .environment(\.look, model.look)
        .navigationTitle(model.title)
        .sheet(isPresented: Bindable(model).guideShown) {
            let after = model.afterGuide
            model.afterGuide = nil
            after?()
        } content: { GuideView(model: model).environment(\.look, model.look) }
        .pairs(model, Bindable(model).pairing)
        .onChange(of: model.opening, initial: true) { if model.opening == .open { model.submit(.RefreshDevices) } }
        .sheet(item: Bindable(model).grouping) { GroupSheet(model: model, zone: $0.id).environment(\.look, model.look) }
        .sheet(item: Bindable(model).merging) { MergeSheet(model: model, merging: $0).environment(\.look, model.look) }
        .sheet(isPresented: .constant(failure.shown)) { stopped.environment(\.look, model.look) }
    }

    private var stopped: some View {
        Sheet(title: failure.title) {
            Text(failure.text).fixedSize(horizontal: false, vertical: true)
            if failure.update == .own { ownUpdate }
        } buttons: {
            VStack(spacing: 8) {
                switch failure.update {
                case .none: EmptyView()
                case .server:
                    answer("Settings_UpdateServer.Content", accent: true) { await model.updateServer() }.disabled(model.computers.updating)
                    if model.computers.updating { ProgressView().controlSize(.small).accessibilityLabel(model.words("Settings_UpdateServer.Content")) }
                case .own:
                    if let line = model.updates.line {
                        ForEach(Array(line.actions.enumerated()), id: \.offset) { index, action in
                            Button(action: action.act) { Text(action.title).frame(maxWidth: .infinity) }
                                .buttonStyle(FilledButtonStyle(accent: index == 0)).keyboardShortcut(index == 0 ? .defaultAction : nil)
                        }
                    } else {
                        answer("Control_UpdateThis", accent: true) { await model.updates.check(asked: true) }.disabled(model.updates.checking)
                    }
                }
                if failure.retry { answer("Error_LibraryRetry", accent: true) { await model.open() } }
                if failure.control {
                    answer("Control_PlayHere") { await model.startOver() }
                    ForEach(model.computers.others.map(Handed.init), id: \.value.announced.id) { found in
                        answer("Control_ControlFound", String(found.value.announced.name)) { await model.startOver(found.value) }
                    }
                }
                answer("Error_LibraryClose") { model.quit() }.keyboardShortcut(.cancelAction)
            }
        }
    }

    @ViewBuilder private var ownUpdate: some View {
        if let line = model.updates.line {
            Text(line.title).font(TextStyle.bodyStrong.font).fixedSize(horizontal: false, vertical: true)
            if !line.message.isEmpty { Text(line.message).fixedSize(horizontal: false, vertical: true) }
            if let percent = line.percent {
                ProgressView(value: percent < 0 ? nil : Double(percent), total: 100).progressViewStyle(.linear).accessibilityLabel(line.title)
            }
        } else if !model.updates.checkSaid.isEmpty {
            Text(model.updates.checkSaid).fixedSize(horizontal: false, vertical: true)
        }
    }

    private enum Remedy { case none, server, own }

    private func answer(_ key: String, _ name: String = "", accent: Bool = false, _ act: @escaping @MainActor () async -> Void) -> some View {
        Button { Task { await act() } } label: { Text(model.words(key, name)).frame(maxWidth: .infinity) }
            .buttonStyle(FilledButtonStyle(accent: accent)).keyboardShortcut(accent ? .defaultAction : nil)
    }

    private func actions(_ notice: Notice) -> [(title: String, act: () -> Void)] {
        var actions: [(title: String, act: () -> Void)] = []
        if notice.playlist != 0 {
            actions.append((model.words("Playlist_Open"), {
                model.notice = nil
                model.choose(.playlist(notice.playlist))
            }))
        }
        if let undo = notice.undo?.value, undo.created || !undo.items.empty() {
            actions.append((model.words("Playlist_Undo"), { model.undo(undo) }))
        }
        if let cleared = notice.cleared { actions.append((model.words("Playlist_Undo"), { model.undoClear(cleared) })) }
        return actions
    }

    private var bar: some View {
        let over = Glass.offered && model.nowPlaying != .Closed
        let look = over ? Look(theme: .dark, accent: model.look.accent, contrast: model.look.contrast) : model.look
        return PlaybackBar(model: model, queueOpen: $queueOpen).focusSection()
            .foregroundStyle(look.color(.textFillColorPrimary))
            .tint(look.color(.accentFillColorDefault))
            .environment(\.look, look)
            .environment(\.colorScheme, look.theme == .light ? .light : .dark)
    }

    private var page: some View {
        let corner = UnevenRoundedRectangle(topLeadingRadius: Corner.overlay)
        return PageView(model: model)
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            .background(model.look.color(.layerFillColorDefault), in: corner)
            .overlay { corner.stroke(model.look.color(.cardStrokeColorDefault)) }
            .clipShape(corner)
    }

    private var failure: (shown: Bool, title: String, text: String, retry: Bool, control: Bool, update: Remedy) {
        guard case .failed(let fault) = model.opening else { return (false, "", "", false, false, .none) }
        let words = model.words, sought = model.computers.sought
        return switch fault {
        case .libraryBusy(let detail):
            (true, words("Error_LibraryUnavailableTitle"), words("Error_LibraryUnavailable", detail), true, false, .none)
        case .settingsBusy(let detail):
            (true, words("Error_SettingsUnavailableTitle"), words("Error_SettingsUnavailable", detail), true, false, .none)
        case .newer: (true, "CamelPlayer", words("Error_NewerData"), false, false, .none)
        case .other(let detail, _):
            (true, "CamelPlayer", words("Error_DataFailed", detail, String(Bridge.dataFolder()) + "/logs"), false, false, .none)
        case .unreached: (true, words("Control_UnreachedTitle", sought), words("Control_UnreachedText"), true, true, .none)
        case .notPaired: (true, words("Control_NotPairedTitle", sought), words("Control_NotPairedText"), false, true, .none)
        case .needsCode: (true, words("Control_NeedsCodeTitle", sought), words("Control_NeedsCodeText"), false, true, .none)
        case .serverTooOld(let theirs):
            (true, words("Control_ServerTooOldTitle", sought), words("Control_ServerTooOldText", theirs, appVersion), false, true, .server)
        case .thisTooOld(let theirs):
            (true, words("Control_ThisTooOldTitle", sought), words("Control_ThisTooOldText", theirs, appVersion), false, true, .own)
        case .cancelled, .changed: (false, "", "", false, false, .none)
        }
    }
}

private struct TitleBar: View {
    let model: AppModel
    @Binding var chosen: Int?
    @Environment(\.look) private var look
    @State private var hovered = false
    @State private var searching = false
    @State private var width: CGFloat = 0

    var body: some View {
        ZStack {
            HStack(spacing: 4) {
                if model.canGoBack {
                    button(.arrowLeft, model.words("Mac_Back")) { model.goBack() }
                }
                button(.textAlignJustify, model.words("Mac_Sidebar")) { model.paneOpen.toggle() }
                if width >= 1000 {
                    Image(nsImage: NSApp.applicationIconImage).resizable().frame(width: 20, height: 20)
                        .padding(.horizontal, 8).accessibilityHidden(true)
                    Text(verbatim: model.title).font(TextStyle.caption.font).lineLimit(1)
                }
                Spacer(minLength: (width + MainWindowSize.SearchBox.width) / 2 + 8)
            }
            .padding(.leading, 80)
            HStack(spacing: 0) {
                SearchField(model: model, chosen: $chosen, searching: $searching)
                Icon.search.text(size: 14).foregroundStyle(look.color(.textFillColorSecondary)).accessibilityHidden(true)
            }
            .padding(.horizontal, 11)
            .frame(width: MainWindowSize.SearchBox.width, height: 32)
            .background(look.color(hovered ? .controlFillColorSecondary : .controlFillColorDefault),
                        in: RoundedRectangle(cornerRadius: Corner.control))
            .overlay { RoundedRectangle(cornerRadius: Corner.control).strokeBorder(look.color(.controlStrokeColorDefault)) }
            .overlay(alignment: .bottom) {
                Rectangle().fill(look.color(searching ? .accentFillColorDefault : .controlStrongStrokeColorDefault))
                    .frame(height: searching ? 2 : 1).padding(.horizontal, 2)
            }
            .onHover { hovered = $0 }
        }
        .frame(height: MainView.titleBar)
        .onGeometryChange(for: CGFloat.self) { $0.size.width } action: { width = $0 }
    }

    private func button(_ icon: Icon, _ name: String, _ action: @escaping () -> Void) -> some View {
        Button(action: action) { icon.text(size: 16).frame(width: 40, height: 36) }
            .buttonStyle(SubtleButtonStyle())
            .accessibilityLabel(name)
            .help(name)
    }
}

private struct NavigationPane: View {
    let model: AppModel
    @Environment(\.look) private var look
    @Environment(\.openSettings) private var openSettings
    @Environment(\.barRoom) private var barRoom

    var body: some View {
        VStack(spacing: 4) {
            ScrollView {
                VStack(spacing: 4) {
                    ForEach(PageTag.library, id: \.self) { item($0) }
                    Rectangle().fill(look.color(.dividerStrokeColorDefault)).frame(height: 1).padding(.vertical, 2)
                    item(.playlists)
                    ForEach(model.playlists, id: \.id) { playlist($0.id, String($0.name)) }
                    row(.star, "Nav_SmartPlaylists.Content", chevron: true) { model.smartOpen.toggle() }
                    if model.smartOpen {
                        ForEach(PageTag.smart, id: \.self) { item($0, indent: model.paneOpen ? 28 : 0) }
                    }
                }
                .padding(.vertical, 4)
            }
            .scrollIndicators(model.paneOpen ? .automatic : .never)
            .contentMargins(.bottom, 0)
            row(.settings, "Settings_Title.Text") { openSettings() }
                .padding(.bottom, 4)
        }
        .frame(width: model.paneOpen ? MainWindowSize.Nav.openPaneLength : 48)
        .modifier(Glass(radius: 12))
        .padding(Glass.offered ? EdgeInsets(top: 0, leading: Glass.gap, bottom: barRoom, trailing: Glass.gap) : EdgeInsets())
        .accessibilityElement(children: .contain)
        .accessibilityLabel(model.words("Mac_Sidebar"))
    }

    private func item(_ tag: PageTag, indent: CGFloat = 0) -> some View {
        row(tag.icon, tag.title, selected: model.trail.selected == tag, indent: indent) { model.choose(.tag(tag)) }
    }

    private func playlist(_ id: Int64, _ name: String) -> some View {
        row(.musicNote1, name, selected: model.trail.page == .playlist(id), indent: model.paneOpen ? 28 : 0) { model.choose(.playlist(id)) }
            .popover(isPresented: Binding(get: { model.renaming == id && model.paneOpen }, set: { if !$0 { model.renaming = nil } }),
                     arrowEdge: .trailing) { RenameBox(model: model, playlist: id, name: name) }
    }

    private func row(_ icon: Icon, _ title: String, selected: Bool = false, indent: CGFloat = 0, chevron: Bool = false,
                     _ action: @escaping () -> Void) -> some View {
        Button(action: action) {
            HStack(spacing: 0) {
                icon.text(size: 18).frame(width: 40)
                if model.paneOpen {
                    Text(model.words(title)).lineLimit(1).padding(.leading, 4)
                    Spacer(minLength: 0)
                    if chevron { (model.smartOpen ? Icon.chevronUp : .chevronDown).text(size: 12).frame(width: 40) }
                }
            }
            .padding(.leading, indent)
            .frame(maxWidth: .infinity, minHeight: 36, alignment: .leading)
            .overlay(alignment: .leading) {
                if selected { Capsule().fill(look.color(.accentFillColorDefault)).frame(width: 3, height: 16) }
            }
        }
        .buttonStyle(SubtleButtonStyle(selected: selected))
        .padding(.horizontal, 4)
        .help(model.paneOpen ? "" : model.words(title))
        .accessibilityLabel(model.words(title))
        .accessibilityAddTraits(selected || chevron && model.smartOpen ? .isSelected : [])
    }
}

private struct RenameBox: View {
    let model: AppModel
    let playlist: Int64
    let name: String
    @State private var text: String
    @FocusState private var focused: Bool

    init(model: AppModel, playlist: Int64, name: String) {
        (self.model, self.playlist, self.name) = (model, playlist, name)
        _text = State(initialValue: name)
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text(model.words("Playlist_NameLabel"))
            TextField("", text: $text).textFieldStyle(.roundedBorder).focused($focused).frame(width: 240)
                .accessibilityLabel(model.words("Playlist_NameLabel"))
                .onSubmit {
                    model.renaming = nil
                    if !text.isEmpty, text != name { Task { await model.rename(playlist, to: text) } }
                }
        }
        .padding(16)
        .onAppear { focused = true }
        .onDisappear { Task { NSApp.mainWindow?.makeFirstResponder(nil) } }
    }
}

private struct FrameMeter: NSViewRepresentable {
    final class Meter: NSView {
        private var link: CADisplayLink?
        private var last: CFTimeInterval = 0, since: CFTimeInterval = 0
        private var intervals: [Double] = []

        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            link?.invalidate()
            guard window != nil else { return }
            link = displayLink(target: self, selector: #selector(tick))
            link?.add(to: .main, forMode: .common)
        }

        @objc private func tick() {
            let now = CACurrentMediaTime()
            if last > 0 { intervals.append((now - last) * 1000) }
            last = now
            if since == 0 { since = now }
            guard now - since >= 2, !intervals.isEmpty else { return }
            intervals.sort()
            let late = intervals.filter { $0 > 25 }.count
            Bridge.logLine(std.string(String(format: "measure: %d frames, p50 %.1f ms, p99 %.1f ms, max %.1f ms, %d over 25 ms",
                                              intervals.count, intervals[intervals.count / 2], intervals[intervals.count * 99 / 100],
                                              intervals.last!, late)))
            intervals.removeAll(keepingCapacity: true)
            since = now
        }
    }

    func makeNSView(context: Context) -> Meter { Meter() }
    func updateNSView(_ view: Meter, context: Context) {}
}
