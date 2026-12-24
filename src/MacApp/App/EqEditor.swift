// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import SwiftUI
import UniformTypeIdentifiers

/// The equalizer's presets, its curve with a point to drag for each band, and a line of controls for each.
struct EqEditor: View {
    let model: AppModel
    let rate: UInt32

    var body: some View {
        let words = model.words, eq = model.settings.eq, bands = Array(eq.bands)
        let presets = eq.presets.map { String($0.name) }, chosen = String(eq.preset), saved = presets.contains(chosen)
        Switch(name: words("Settings_Eq.Header"), text: words("Settings_Eq.OnContent"), on: model.setting(\.eq.enabled) { $0.eq.enabled = $1 })
            .padding(.top, 8)
        VStack(alignment: .leading, spacing: 6) {
            Text(words("Settings_EqPreset.Header")).accessibilityHidden(true)
            Flow(spacing: 8) {
                Picker(words("Settings_EqPreset.Header"), selection: Binding { saved ? chosen : "" } set: { name in
                    guard let preset = eq.presets.first(where: { $0.name == std.string(name) }) else { return }
                    model.change { ($0.eq.bands, $0.eq.preset) = (preset.bands, preset.name) }
                }) {
                    if !saved { Text(words("Settings_EqPreset.PlaceholderText")).tag("") }
                    ForEach(presets, id: \.self) { Text($0).tag($0) }
                }
                .labelsHidden().frame(width: 240, height: 32, alignment: .leading).textTint()
                Button(words("Settings_EqSavePreset.Content")) { Task { await model.saveEqPreset() } }
                Button(words("Settings_EqDeletePreset.Content")) {
                    model.change { s in
                        s.eq.presets = .init(s.eq.presets.filter { $0.name != s.eq.preset })
                        s.eq.preset = ""
                    }
                }
                .disabled(!saved)
                Button(words("Settings_EqImport.Content")) { Task { await model.importEq() } }
                Button(words("Settings_EqExport.Content")) { model.exportEq(rate) }
                Button(words("Settings_EqReset.Content")) { model.change { ($0.eq.bands, $0.eq.preset) = (camel.defaultEqBands(), "") } }
            }
            .buttonStyle(FilledButtonStyle())
        }
        EqCurve(model: model, rate: rate, bands: bands)
        ScrollView(.horizontal) {
            Grid(alignment: .leading, horizontalSpacing: 8, verticalSpacing: 6) {
                GridRow {
                    ForEach(["", "Eq_Column_Type", "Eq_Column_Channels", "Eq_Column_Frequency", "Eq_Column_Gain", "Eq_Column_Q",
                             "Eq_Column_Slope"], id: \.self) { Text($0.isEmpty ? "" : words($0)) }
                }
                .font(TextStyle.caption.font).foregroundStyle(model.look.color(.textFillColorSecondary)).accessibilityHidden(true)
                ForEach(bands.indices, id: \.self) { BandRow(model: model, index: $0, band: bands[$0]) }
            }
        }
        Button(words("Settings_EqAddBand.Content")) {
            model.changeBands { $0.append(camel.EqBand(kind: .Peaking, channels: .All, slope: 12, frequencyHz: 1000, gainDb: 0, q: 0.71, enabled: true)) }
        }
        .buttonStyle(FilledButtonStyle()).disabled(bands.count >= Int(Bridge.kMaxEqBands))
        Note(words("Settings_EqNote.Text"), folded: words)
    }
}

/// Where a frequency and a level stand in the curve's picture.
struct EqScale {
    static let low = 20.0, high = 20000.0, handle = 18.0
    let size: CGSize
    /// The level at the picture's top and bottom.
    var range = 12.0

    /// What takes in the highest of the bands' gains.
    static func range(for bands: [camel.EqBand]) -> Double {
        let largest = bands.filter { $0.enabled && $0.kind.hasGain }.map { abs($0.gainDb) }.max() ?? 0
        return min(max(((largest + 3) / 3).rounded(.up) * 3, 12), 60)
    }

    func x(_ hz: Double) -> Double { size.width * log(min(max(hz, Self.low), Self.high) / Self.low) / log(Self.high / Self.low) }
    func hz(_ x: Double) -> Double { Self.low * pow(Self.high / Self.low, min(max(x / max(1, size.width), 0), 1)) }
    func y(_ db: Double) -> Double { size.height / 2 - min(max(db, -range), range) / range * reach }
    func db(_ y: Double) -> Double { min(max((size.height / 2 - y) / max(1, reach) * range, -range), range) }
    private var reach: Double { (size.height - Self.handle) / 2 }
}

private struct EqCurve: View {
    let model: AppModel
    let rate: UInt32
    let bands: [camel.EqBand]
    /// The point being dragged, and the scale it began with: were that to change, the point would leave the pointer.
    @State private var dragged: (band: Int, range: Double)?
    @Environment(\.look) private var look

    var body: some View {
        let words = model.words, response = Bridge.eqResponse(model.settings.eq, rate)
        let left = Array(response.leftDb), right = Array(response.rightDb)
        GeometryReader { space in
            let scale = EqScale(size: space.size, range: dragged?.range ?? EqScale.range(for: bands))
            ZStack(alignment: .topLeading) {
                Canvas { picture, size in draw(&picture, size, scale, left, right) }.accessibilityHidden(true)
                ForEach(bands.indices, id: \.self) { index in
                    let band = bands[index]
                    Text("\(index + 1)").font(TextStyle.caption.font)
                        .foregroundStyle(look.color(band.enabled ? .textOnAccentFillColorPrimary : .textFillColorPrimary))
                        .frame(width: EqScale.handle, height: EqScale.handle)
                        .background(look.color(band.enabled ? .accentFillColorDefault : .controlFillColorDefault), in: Circle())
                        .overlay { Circle().strokeBorder(look.color(.controlStrongStrokeColorDefault)) }
                        .contentShape(Circle())
                        .overlay(PointerCatcher(wheel: { turn(index, $0) }))
                        .gesture(DragGesture(minimumDistance: 0, coordinateSpace: .named(Self.space))
                            .onChanged { drag(index, to: $0.location, scale) }
                            .onEnded { _ in
                                dragged = nil
                                model.change { _ in }
                            })
                        .position(x: scale.x(band.frequencyHz), y: scale.y(level(band, left)))
                        .accessibilityLabel(words("Eq_Band", "\(index + 1)"))
                }
            }
            .coordinateSpace(.named(Self.space))
        }
        .frame(height: 220)
        .clipShape(RoundedRectangle(cornerRadius: Corner.control))
        .overlay { RoundedRectangle(cornerRadius: Corner.control).strokeBorder(look.color(.cardStrokeColorDefault)) }
    }

    private static let space = "EqCurve"

    /// A point without a gain of its own sits on the curve.
    private func level(_ band: camel.EqBand, _ curve: [Double]) -> Double {
        guard !band.kind.hasGain, !curve.isEmpty else { return band.gainDb }
        return curve[Int((EqScale(size: CGSize(width: 1, height: 0)).x(band.frequencyHz) * Double(curve.count - 1)).rounded())]
    }

    private func drag(_ index: Int, to point: CGPoint, _ scale: EqScale) {
        if dragged == nil { dragged = (index, scale.range) }
        guard dragged?.band == index else { return }
        model.changeBands(soon: true) { bands in
            guard bands.indices.contains(index) else { return }
            bands[index].frequencyHz = scale.hz(point.x).rounded()
            if bands[index].kind.hasGain { bands[index].gainDb = (scale.db(point.y) * 10).rounded() / 10 }
        }
    }

    private func turn(_ index: Int, _ notches: Int) {
        model.changeBands(soon: true) { bands in
            guard bands.indices.contains(index) else { return }
            bands[index].q = min(max((bands[index].q * pow(1.1, Double(notches)) * 100).rounded() / 100, 0.01), 100)
        }
    }

    private func draw(_ picture: inout GraphicsContext, _ size: CGSize, _ scale: EqScale, _ left: [Double], _ right: [Double]) {
        func line(_ from: CGPoint, _ to: CGPoint, _ paint: Paint) {
            picture.stroke(Path { $0.move(to: from); $0.addLine(to: to) }, with: .color(look.color(paint)))
        }
        func label(_ text: String, _ x: Double, _ y: Double) {
            picture.draw(Text(verbatim: text).font(TextStyle.caption.font).foregroundStyle(look.color(.textFillColorSecondary)),
                         at: CGPoint(x: x, y: y), anchor: .topLeading)
        }
        for hz in [20.0, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000] {
            let x = scale.x(hz)
            line(CGPoint(x: x, y: 0), CGPoint(x: x, y: size.height), .dividerStrokeColorDefault)
            label(String(format: hz < 1000 ? "%g" : "%gk", hz < 1000 ? hz : hz / 1000), min(x + 2, size.width - 28), size.height - 16)
        }
        for db in [-scale.range, -scale.range / 2, 0, scale.range / 2, scale.range] {
            let y = scale.y(db)
            line(CGPoint(x: 0, y: y), CGPoint(x: size.width, y: y), db == 0 ? .controlStrongStrokeColorDefault : .dividerStrokeColorDefault)
            label(String(format: "%+g dB", db), 2, min(max(y - 16, 0), size.height - 32))
        }
        picture.opacity = model.settings.eq.enabled ? 1 : 0.45
        let split = bands.contains { $0.enabled && $0.channels != .All }
        for (curve, paint) in [(split ? right : [], Paint.textFillColorSecondary), (left, .accentFillColorDefault)] {
            let points = curve.enumerated().map { CGPoint(x: size.width * Double($0) / Double(curve.count - 1), y: scale.y($1)) }
            picture.stroke(Path { $0.addLines(points) }, with: .color(look.color(paint)), lineWidth: 2)
        }
    }
}

private struct BandRow: View {
    let model: AppModel
    let index: Int
    let band: camel.EqBand

    var body: some View {
        let words = model.words, number = "\(index + 1)"
        let named = { (column: String) in words("Eq_BandControl", number, words(column)) }
        GridRow {
            HStack(spacing: 6) {
                Toggle(words("Eq_Band", number), isOn: value(\.enabled)).toggleStyle(.checkbox)
                Text(number).accessibilityHidden(true)
            }
            .frame(width: 56, alignment: .leading)
            Picker(named("Eq_Column_Type"), selection: value(\.kind)) {
                ForEach(camel.EqKind.all, id: \.0) { Text(words("Eq_Kind_" + $0.1)).tag($0.0) }
            }
            .frame(width: 120, alignment: .leading).textTint()
            Picker(named("Eq_Column_Channels"), selection: value(\.channels)) {
                ForEach([(camel.EqChannels.All, "All"), (.Left, "Left"), (.Right, "Right")], id: \.0) { Text(words("Eq_Channels_" + $0.1)).tag($0.0) }
            }
            .frame(width: 96, alignment: .leading).textTint()
            field(named("Eq_Column_Frequency"), \.frequencyHz, 1...1_000_000, 96)
            field(named("Eq_Column_Gain"), \.gainDb, -60...60, 80).disabled(!band.kind.hasGain)
            field(named("Eq_Column_Q"), \.q, 0.01...100, 72).disabled(band.kind.hasSlope && band.slope != 12)
            Picker(named("Eq_Column_Slope"), selection: value(\.slope)) {
                ForEach([6, 12, 18, 24, 36, 48] as [UInt32], id: \.self) { Text(verbatim: "\($0) dB").tag($0) }
            }
            .frame(width: 96, alignment: .leading).textTint().disabled(!band.kind.hasSlope)
            Button { model.changeBands { if $0.indices.contains(index) { $0.remove(at: index) } } } label: {
                Icon.dismiss.text(size: 12).frame(width: 28, height: 28)
            }
            .buttonStyle(SubtleButtonStyle()).help(words("Eq_RemoveBand")).accessibilityLabel(words("Eq_RemoveBandNumber", number))
        }
        .labelsHidden()
    }

    private func value<Value>(_ path: WritableKeyPath<camel.EqBand, Value>) -> Binding<Value> {
        Binding { band[keyPath: path] } set: { next in
            model.changeBands { if $0.indices.contains(index) { $0[index][keyPath: path] = next } }
        }
    }

    private func field(_ name: String, _ path: WritableKeyPath<camel.EqBand, Double>, _ range: ClosedRange<Double>, _ width: CGFloat) -> some View {
        let held = value(path)
        return TextField(name, value: Binding { held.wrappedValue } set: { typed in
            let next = min(max(typed, range.lowerBound), range.upperBound)
            if next != held.wrappedValue { held.wrappedValue = next }
        }, format: .number.grouping(.never).precision(.fractionLength(0...2)))
            .textFieldStyle(.roundedBorder).frame(width: width)
    }
}

extension camel.EqKind {
    static var all: [(camel.EqKind, String)] {
        [(.Peaking, "Peaking"), (.LowShelf, "LowShelf"), (.HighShelf, "HighShelf"), (.LowPass, "LowPass"), (.HighPass, "HighPass"),
         (.BandPass, "BandPass"), (.Notch, "Notch"), (.AllPass, "AllPass")]
    }
    var hasGain: Bool { self == .Peaking || self == .LowShelf || self == .HighShelf }
    var hasSlope: Bool { self == .LowPass || self == .HighPass }
}

extension AppModel {
    func changeBands(soon: Bool = false, _ edit: (inout [camel.EqBand]) -> Void) {
        var bands = Array(settings.eq.bands)
        edit(&bands)
        if soon { changeSoon { $0.eq.bands = .init(bands) } } else { change { $0.eq.bands = .init(bands) } }
    }

    fileprivate func saveEqPreset() async {
        let typed = await Dialog.text(words("Eq_SaveTitle"), label: words("Eq_PresetName"), value: String(settings.eq.preset),
                                      primary: words("Eq_Save"), cancel: words("Reset_Cancel"))
        guard let name = typed?.trimmingCharacters(in: .whitespaces), !name.isEmpty else { return }
        change { $0 = Bridge.withEqPreset($0, std.string(name), $0.eq.bands) }
    }

    /// The filters become a preset named after the file, and the equalizer turns on.
    fileprivate func importEq() async {
        let panel = NSOpenPanel()
        panel.allowedContentTypes = [.plainText]
        guard panel.runModal() == .OK, let file = panel.url else { return }
        let found = Bridge.importEq(settings, std.string(file.path(percentEncoded: false)))
        guard found.read else {
            return await Dialog.tell(words("Eq_ImportTitle"), words("Eq_ImportFailed"), close: words("Move_Close"))
        }
        change { $0 = found.settings }
        let notes = [(found.held, "Eq_ImportHeld"), (found.dropped, "Eq_ImportDropped")]
            .filter { !$0.0.empty() }.map { words($0.1, $0.0.map { "\($0)" }.joined(separator: ", ")) }
        if !notes.isEmpty { await Dialog.tell(words("Eq_ImportTitle"), notes.joined(separator: "\n\n"), close: words("Move_Close")) }
    }

    fileprivate func exportEq(_ rate: UInt32) {
        let panel = NSSavePanel(), name = String(settings.eq.preset)
        (panel.allowedContentTypes, panel.isExtensionHidden) = ([.plainText], false)
        panel.nameFieldStringValue = (name.isEmpty ? "CamelPlayer EQ" : name.replacing("/", with: "-")) + ".txt"
        guard panel.runModal() == .OK, let file = panel.url else { return }
        do { try Data(String(Bridge.eqText(settings.eq, rate)).utf8).write(to: file) } catch {
            show(Notice(kind: .failed, title: words("Eq_ExportFailed"), message: file.path(percentEncoded: false)))
        }
    }
}
