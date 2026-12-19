// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI

struct MainView: View {
    let model: AppModel
    @State private var chosen: Int?
    static let titleBar: CGFloat = 48

    var body: some View {
        VStack(spacing: 0) {
            TitleBar(model: model, chosen: $chosen).background(TitleBarHeight(height: Self.titleBar))
            if !model.recovery.isEmpty {
                InfoBar(title: model.words("Recovery_Title"), message: model.recovery,
                        closeName: model.words("Error_LibraryClose"), close: model.closeRecovery)
            }
            HStack(spacing: 0) {
                NavigationPane(model: model)
                page
            }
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
                // Mica keeps close to the theme's own ground, with a hint of what lies behind.
                Backdrop().overlay(model.look.color(.solidBackgroundFillColorBase).opacity(0.8))
            }
        }
        .frame(minWidth: 860, minHeight: 600)
        .ignoresSafeArea()
        .font(TextStyle.body.font)
        .foregroundStyle(model.look.color(.textFillColorPrimary))
        .tint(model.look.color(.accentFillColorDefault))
        .environment(\.look, model.look)
        .sheet(isPresented: Bindable(model).guideShown) {
            GuideView(model: model).environment(\.look, model.look)
        }
        .alert(failure.title, isPresented: .constant(failure.shown)) {
            if failure.retry { Button(model.words("Error_LibraryRetry")) { Task { await model.open() } } }
            Button(model.words("Error_LibraryClose"), role: .cancel) { NSApp.terminate(nil) }
        } message: {
            Text(failure.text)
        }
    }

    private var page: some View {
        let corner = UnevenRoundedRectangle(topLeadingRadius: Corner.overlay)
        return PageView(model: model)
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            .background(model.look.color(.layerFillColorDefault), in: corner)
            .overlay { corner.stroke(model.look.color(.cardStrokeColorDefault)) }
            .clipShape(corner)
    }

    private var failure: (shown: Bool, title: String, text: String, retry: Bool) {
        guard case .failed(let fault) = model.opening else { return (false, "", "", false) }
        let words = model.words
        return switch fault {
        case .libraryBusy(let detail):
            (true, words("Error_LibraryUnavailableTitle"), words("Error_LibraryUnavailable", detail), true)
        case .settingsBusy(let detail):
            (true, words("Error_SettingsUnavailableTitle"), words("Error_SettingsUnavailable", detail), true)
        case .newer: (true, "CamelPlayer", words("Error_NewerData"), false)
        case .other(let detail):
            (true, "CamelPlayer", words("Error_DataFailed", detail, String(Bridge.dataFolder()) + "/logs"), false)
        case .cancelled, .changed: (false, "", "", false)
        }
    }
}

private struct TitleBar: View {
    let model: AppModel
    @Binding var chosen: Int?
    @Environment(\.look) private var look
    @State private var hovered = false
    @State private var width: CGFloat = 0

    var body: some View {
        ZStack {
            HStack(spacing: 4) {
                if model.trail.canGoBack {
                    button(.arrowLeft, model.words("Mac_Back")) { model.trail.goBack() }
                }
                button(.textAlignJustify, model.words("Mac_Sidebar")) { model.paneOpen.toggle() }
                if width >= 1000 { // a narrower window's search field would lie over the name
                    Image(nsImage: NSApp.applicationIconImage).resizable().frame(width: 20, height: 20)
                        .padding(.horizontal, 8).accessibilityHidden(true)
                    Text(verbatim: "CamelPlayer").font(TextStyle.caption.font)
                }
                Spacer()
            }
            .padding(.leading, 80) // the window's own buttons
            HStack(spacing: 0) {
                SearchField(model: model, chosen: $chosen)
                Icon.search.text(size: 14).foregroundStyle(look.color(.textFillColorSecondary)).accessibilityHidden(true)
            }
            .padding(.horizontal, 11)
            .frame(width: MainWindowSize.SearchBox.width, height: 32)
            .background(look.color(hovered ? .controlFillColorSecondary : .controlFillColorDefault),
                        in: RoundedRectangle(cornerRadius: Corner.control))
            .overlay { RoundedRectangle(cornerRadius: Corner.control).strokeBorder(look.color(.controlStrokeColorDefault)) }
            .overlay(alignment: .bottom) {
                Rectangle().fill(look.color(.controlStrongStrokeColorDefault)).frame(height: 1).padding(.horizontal, 2)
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

    var body: some View {
        VStack(spacing: 4) {
            ScrollView {
                VStack(spacing: 4) {
                    ForEach(PageTag.library, id: \.self) { item($0) }
                    Rectangle().fill(look.color(.dividerStrokeColorDefault)).frame(height: 1).padding(.vertical, 2)
                    item(.playlists)
                    row(.star, "Nav_SmartPlaylists.Content", chevron: true) { model.smartOpen.toggle() }
                    if model.smartOpen {
                        ForEach(PageTag.smart, id: \.self) { item($0, indent: model.paneOpen ? 28 : 0) }
                    }
                }
                .padding(.vertical, 4)
            }
            .scrollIndicators(.automatic)
            row(.settings, "Settings_Title.Text") { openSettings() }
                .padding(.bottom, 4)
        }
        .frame(width: model.paneOpen ? MainWindowSize.Nav.openPaneLength : 48)
        .accessibilityElement(children: .contain)
        .accessibilityLabel(model.words("Mac_Sidebar"))
    }

    private func item(_ tag: PageTag, indent: CGFloat = 0) -> some View {
        row(tag.icon, tag.title, selected: model.trail.selected == tag, indent: indent) { model.trail.choose(tag) }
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
        .accessibilityAddTraits(selected ? .isSelected : [])
    }
}

/// The page shown. Each stands in with its title until its own task makes it (MAC-R12, R21 to R24).
private struct PageView: View {
    let model: AppModel
    @Environment(\.look) private var look

    var body: some View {
        VStack(alignment: .leading, spacing: MainWindowSize.PlaceholderPanel.spacing) {
            Text(title).font(TextStyle.title.font).lineLimit(1).accessibilityAddTraits(.isHeader)
            if model.opening == .waiting {
                ProgressView()
            } else {
                Text(model.words("Placeholder_Text.Text")).foregroundStyle(look.color(.textFillColorSecondary))
            }
        }
        .padding(EdgeInsets(top: 24, leading: 32, bottom: 16, trailing: 32))
    }

    private var title: String {
        switch model.trail.page {
        case .tag(let tag): model.words(tag.title)
        case .album(_, let title): title
        case .artist(let name): name
        case .search(let text): model.words("Search_Title", text)
        }
    }
}
