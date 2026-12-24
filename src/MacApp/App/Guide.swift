// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI

/// The first-run guide: this Mac's role, who may control it, the look, the music folders and the output.
struct GuideView: View {
    let model: AppModel
    @Environment(\.look) private var look
    @State private var step = Step.welcome
    @State private var backend = camel.Backend.CoreAudio
    @State private var device = ""
    @State private var controls = false
    @State private var allows = false

    private enum Step: Int, CaseIterable {
        case welcome, control, theme, folders, output, done
        var title: String {
            ["Guide_WelcomeTitle", "Guide_ControlTitle", "Guide_ThemeTitle", "Guide_FoldersTitle", "Guide_OutputTitle", "Guide_DoneTitle"][rawValue]
        }
    }

    private var steps: [Step] { Step.allCases.filter { ![.control, .output].contains($0) || !model.elsewhere } }
    private var place: Int { steps.firstIndex(of: step) ?? 0 }

    var body: some View {
        let words = model.words
        VStack(spacing: 0) {
            VStack(alignment: .leading, spacing: 12) {
                Text(words(step.title)).font(TextStyle.subtitle.font).accessibilityAddTraits(.isHeader)
                Text(words("Guide_Step", "\(place + 1)", "\(steps.count)"))
                    .font(TextStyle.caption.font).foregroundStyle(look.color(.textFillColorSecondary))
                content
                Spacer(minLength: 0)
            }
            .padding(24)
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            HStack(spacing: 8) {
                Button { forward() } label: { wide(step == .done ? "Guide_Finish" : "Guide_Next") }
                    .buttonStyle(FilledButtonStyle(accent: true)).keyboardShortcut(.defaultAction)
                if step != .welcome {
                    Button { step = steps[place - 1] } label: { wide("Guide_Back") }
                        .buttonStyle(FilledButtonStyle())
                }
                if step != .done {
                    Button { finish() } label: { wide("Guide_Skip") }
                        .buttonStyle(FilledButtonStyle()).keyboardShortcut(.cancelAction)
                }
            }
            .padding(24)
            .background(look.color(.solidBackgroundFillColorBase))
        }
        .frame(width: 500, height: 420)
        .background(look.color(.layerFillColorAlt))
        .font(TextStyle.body.font)
        .foregroundStyle(look.color(.textFillColorPrimary))
        .onAppear {
            allows = model.settings.allowControl
            backend = model.settings.backend
            device = saved(backend)
        }
    }

    private func wide(_ key: String) -> some View { Text(model.words(key)).frame(maxWidth: .infinity) }

    @ViewBuilder private var content: some View {
        let words = model.words
        switch step {
        case .welcome:
            Text(words("Guide_Welcome"))
            if !model.elsewhere {
                Text(words("Guide_Role")).accessibilityHidden(true)
                either("Guide_Role", $controls, "Guide_RolePlay", "Guide_RoleControl")
                Text(words("Guide_RoleNote"))
            }
        case .control:
            Text(words("Guide_Control"))
            either("Guide_Control", $allows, "Guide_ControlNo", "Guide_ControlYes")
        case .theme:
            Text(words("Guide_Theme"))
            ThemePicker(model: model).pickerStyle(.radioGroup).labelsHidden()
        case .folders:
            Text(words("Guide_Folders"))
            AddFolderButton(model: model)
            ScrollView {
                VStack(alignment: .leading, spacing: 8) {
                    ForEach(model.roots.map { (id: $0.id, name: String($0.name), location: String($0.location)) }, id: \.id) { root in
                        VStack(alignment: .leading, spacing: 0) {
                            Text(root.name)
                            Text(root.location).font(TextStyle.caption.font).foregroundStyle(look.color(.textFillColorSecondary))
                        }
                        .accessibilityElement(children: .combine)
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
            }
            .frame(maxHeight: 200)
        case .output:
            Text(words("Guide_Output"))
            labelled("Settings_Backend.Header") {
                Picker("", selection: $backend) {
                    Text(verbatim: "CoreAudio").tag(camel.Backend.CoreAudio)
                    Text(words("Settings_NetworkGroup.Text")).tag(camel.Backend.Network)
                    Text(verbatim: "AirPlay").tag(camel.Backend.AirPlay)
                    Text(verbatim: "HQPlayer").tag(camel.Backend.HQPlayer)
                }
                .frame(width: 320, alignment: .leading).textTint()
                .onChange(of: backend) { device = saved(backend) }
            }
            labelled("Settings_Device.Header") {
                Picker("", selection: $device) {
                    if backend == .CoreAudio { Text(words("Mac_DeviceDefault")).tag("") }
                    ForEach(listed, id: \.id) { Text($0.name).tag($0.id) }
                }
                .frame(width: 420, alignment: .leading).textTint()
            }
        case .done: Text(words("Guide_Done"))
        }
    }

    private func either(_ key: String, _ on: Binding<Bool>, _ no: String, _ yes: String) -> some View {
        Picker(model.words(key), selection: on) {
            Text(model.words(no)).tag(false)
            Text(model.words(yes)).tag(true)
        }
        .pickerStyle(.radioGroup).labelsHidden()
    }

    private func labelled(_ key: String, @ViewBuilder _ control: () -> some View) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            Text(model.words(key))
            control().labelsHidden().accessibilityLabel(model.words(key))
        }
    }

    private var listed: [(id: String, name: String)] {
        let devices = model.devices
        let list = switch backend {
        case .Network: devices.network
        case .AirPlay: devices.airplay
        case .HQPlayer: devices.hqplayer
        default: devices.coreaudio
        }
        return list.filter { $0.unsupported.empty() }.map { (String($0.id), String($0.name)) }
    }

    private func saved(_ backend: camel.Backend) -> String {
        switch backend {
        case .Network: String(model.settings.network.udn)
        case .AirPlay: String(model.settings.airplay.deviceId)
        case .HQPlayer: String(model.settings.hqplayer.address)
        default: String(model.settings.coreaudio.deviceId)
        }
    }

    private func forward() {
        if step == .welcome, controls {
            model.afterGuide = { [model] in model.pairing = PairAsk() }
            return finish()
        }
        guard step == .done else {
            step = steps[place + 1]
            return
        }
        // A network output with nothing chosen keeps the output in use.
        if !model.elsewhere, listed.contains(where: { $0.id == device }) || backend == .CoreAudio && device.isEmpty {
            model.chooseOutput(backend, device)
        }
        if allows, !model.settings.allowControl { model.afterGuide = { [model] in Task { await model.allowControl() } } }
        finish()
    }

    private func finish() {
        model.change { $0.firstRunDone = true }
        model.guideShown = false
    }
}

struct ThemePicker: View {
    let model: AppModel

    var body: some View {
        Picker(model.words("Settings_Theme.Header"), selection: Binding { model.settings.theme } set: { theme in
            model.change { $0.theme = theme }
        }) {
            Text(model.words("Theme_System")).tag(camel.Theme.System)
            Text(model.words("Theme_Light")).tag(camel.Theme.Light)
            Text(model.words("Theme_Dark")).tag(camel.Theme.Dark)
            Text(model.words("Theme_Black")).tag(camel.Theme.Black)
        }
    }
}
