// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI

/// Settings › Interface as far as the window needs it; MAC-R14 makes the rest of Settings.
struct SettingsView: View {
    let model: AppModel
    @Environment(\.openWindow) private var openWindow

    var body: some View {
        let words = model.words
        VStack(alignment: .leading, spacing: 16) {
            Text(words("Settings_Interface.Text")).font(TextStyle.subtitle.font).accessibilityAddTraits(.isHeader)
            Form {
                Picker(words("Settings_Language.Header"), selection: Binding { String(model.settings.language) } set: { language in
                    model.change { $0.language = std.string(language) }
                }) {
                    Text(words("Lang_System")).tag("")
                    Text(verbatim: "繁體中文").tag("zh-TW")
                    Text(verbatim: "English").tag("en-US")
                }
                ThemePicker(model: model)
            }
            .frame(width: 320)
            Button(words("Settings_Guide.Content")) {
                openWindow(id: CamelPlayerWindow.id)
                model.guideShown = true
            }
            .buttonStyle(FilledButtonStyle())
        }
        .padding(MainWindowSize.SettingsCardStyle.padding)
        .background(model.look.color(.cardBackgroundFillColorDefault),
                    in: RoundedRectangle(cornerRadius: MainWindowSize.SettingsCardStyle.cornerRadius))
        .overlay {
            RoundedRectangle(cornerRadius: MainWindowSize.SettingsCardStyle.cornerRadius)
                .strokeBorder(model.look.color(.cardStrokeColorDefault))
        }
        .padding(24)
        .navigationTitle(words("Settings_Title.Text"))
        .background(model.look.color(.solidBackgroundFillColorBase))
        .font(TextStyle.body.font)
        .foregroundStyle(model.look.color(.textFillColorPrimary))
        .environment(\.look, model.look)
        .disabled(model.opening != .open)
    }
}

enum CamelPlayerWindow { static let id = "main" }
