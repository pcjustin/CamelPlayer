// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI

/// What becomes of the signal from the file to the device (docs/Plan.md §5.2, §8.1), a step for each that changes or
/// carries it, in the Engine's order.
struct SignalPath: Equatable {
    enum State: Equatable {
        case bitPerfect, lossless, lossy, processed, atTrackChanges

        var color: Paint {
            switch self {
            case .bitPerfect: .systemFillColorSuccess
            case .lossless: .systemFillColorCaution
            case .lossy: .systemFillColorNeutral
            case .processed, .atTrackChanges: .systemFillColorCritical
            }
        }

        var key: String {
            switch self {
            case .bitPerfect: "Lamp_BitPerfect"
            case .lossless: "Lamp_Lossless"
            case .lossy: "Lamp_Lossy"
            case .processed: "Lamp_Processed"
            case .atTrackChanges: "SignalPath_StateAtTrackChanges"
            }
        }
    }

    enum Stage: CaseIterable { case source, processing, output }

    struct Step: Equatable {
        let stage: Stage
        let name: String
        var detail = ""
        let state: State
        /// The device's or receiver's own name, on a line of its own.
        var device = ""
    }

    var state = State.bitPerfect
    var verdict = "", route = "", note = ""
    /// A lossy source that was processed as well, which the verdict does not say.
    var lossy = false
    /// "DoP · DSP bypassed" and why, of raw DSD.
    var bypass = "", bypassTip = ""
    /// The DSP chain changes the signal.
    var dsp = false
    /// How many devices play together.
    var group = 0
    var steps: [Step] = []

    /// Nothing while no stream is open.
    init?(_ snapshot: Server.Snapshot, _ words: Words) {
        let playback = snapshot.playback
        guard let output = playback.output.value, let source = playback.source.value else { return nil }
        let format = playback.format.value, known = format.map { String(Bridge.formatText($0)) } ?? ""
        let lossySource = format.map { camel.audio.isLossy($0) } ?? false
        let plan = playback.plan.value ?? camel.audio.OutputPlan()
        let bits = source.bitsPerSample, described = String(camel.audio.describe(output)), mode = Self.mode(String(playback.outputMode), words)

        state = switch plan.state {
        case .BitPerfect: .bitPerfect
        case .LosslessConversion: .lossless
        case .LossySource: .lossy
        default: .processed
        }
        // HQPlayer processes what it is sent: only CamelPlayer's part is bit-perfect.
        verdict = words(playback.backend == .HQPlayer && state == .bitPerfect ? "Lamp_BitPerfectToHQPlayer" : state.key)
        lossy = lossySource && state != .lossy
        // DSD the modulator makes has passed the DSP chain.
        let raw = (plan.dsd == .Dop || plan.dsd == .Native) && plan.modulatorOrder == 0
        if raw {
            bypass = (plan.dsd == .Dop ? "DoP" : "DSD") + " · " + words("SignalPath_DspBypassed")
            bypassTip = words(plan.remodulate ? "Badge_DspBypassedRemodulatedTip" : "Badge_DspBypassedTip")
        }
        let depth = plan.dsd != .None ? "" : lossySource ? " → \(bits)-bit PCM" : " \(bits)-bit"
        route = "\(known)\(depth) → \(mode) · \(described)"

        var stage = Stage.source
        func add(_ name: String, _ detail: String, _ state: State, device: String = "") {
            steps.append(Step(stage: stage, name: name, detail: detail, state: state, device: device))
        }
        func rate(_ hertz: Double) -> String { String(format: "%.1f", hertz / 1000) }
        func dsd(_ bytes: UInt32) -> String { "DSD\(bytes * 8 / 44100)" }

        let read: State = lossySource ? .lossy : .bitPerfect, channels = "\(source.channels) ch"
        add(words("SignalPath_File"), format == .Dsd // the decoder counts byte frames of eight DSD samples
            ? "\(dsd(source.sampleRate)) · \(String(format: "%.4f", Double(source.sampleRate) * 8 / 1e6)) MHz · \(channels)"
            : "\(known) · \(rate(Double(source.sampleRate))) kHz" + (lossySource ? "" : " · \(bits)-bit") + " · \(channels)", read)
        let decoder = String(Bridge.decoderText())
        add(words("SignalPath_Decoder"), lossySource ? "\(decoder) · \(bits)-bit PCM" : decoder, read)

        stage = .processing
        if plan.duplicate { add(words("SignalPath_Duplicate"), "2 ch", .bitPerfect) }
        if plan.downmix { add(words("SignalPath_Downmix"), "\(source.channels)→2 ch", .processed) }
        let decimated = plan.dsd == .Pcm || plan.modulatorOrder != 0 && bits == 1
        if decimated { add(words("SignalPath_DsdToPcm"), "352.8 kHz", .processed) }
        let outBytes = plan.dsd == .Dop ? output.sampleRate * 2 : output.sampleRate
        if plan.remodulate { add(words("SignalPath_DsdRemodulate"), "\(dsd(source.sampleRate)) → \(dsd(outBytes))", .processed) }
        // The decimator always produces 352.8 kHz; soxr then takes it to the output rate, or to the 352.8 kHz the modulator
        // starts from.
        let from = decimated ? 352_800 : Double(source.sampleRate), to = plan.modulatorOrder != 0 ? 352_800 : Double(output.sampleRate)
        if plan.resample, from != to { add(words("SignalPath_Resample"), "\(rate(from))→\(rate(to)) kHz", .processed) }
        // The track's ReplayGain, the chain's nodes in order, then the volume; raw DSD bypasses them all.
        if !raw {
            if plan.gainDb != 0 { add(words("SignalPath_ReplayGain"), String(format: "%+.1f dB", plan.gainDb), .processed) }
            for node in plan.dsp {
                let name = switch node {
                case .Eq: "SignalPath_Eq"
                case .Crossfeed: "SignalPath_Crossfeed"
                case .Mono: "SignalPath_Mono"
                default: "SignalPath_Convolution"
                }
                add(words(name), "", .processed)
            }
            if plan.muted { add(words("SignalPath_Muted"), "", .processed) }
            else if plan.volumeDb != 0 { add(words("SignalPath_Volume"), decibels(plan.volumeDb), .processed) }
            // Only track changes are mixed; between them the path is as shown.
            if plan.crossfadeSeconds > 0 {
                add(words("SignalPath_Crossfade"), words("SignalPath_AtTrackChanges", String(format: "%.1f", plan.crossfadeSeconds)),
                    .atTrackChanges)
            }
        }
        dsp = !plan.dsp.empty() || plan.gainDb != 0 || plan.volumeDb != 0 || plan.muted

        stage = .output
        if plan.modulatorOrder != 0 {
            add(words("SignalPath_Modulator"), words("SignalPath_ModulatorDetail", "\(plan.modulatorOrder)", dsd(outBytes)), .processed)
        }
        let rawState: State = plan.remodulate || plan.modulatorOrder != 0 ? .processed : .bitPerfect
        let rawDetail = plan.modulatorOrder != 0 ? "" : words("SignalPath_DspBypassed")
        let container = camel.audio.bytesPerSample(output.type) * 8
        // The chain's output is quantized once, at the device depth up to 24 bits.
        if plan.dsd == .Dop { add("DoP", rawDetail, rawState) }
        else if plan.dsd == .Native { add(words("SignalPath_NativeDsd"), rawDetail, rawState) }
        else if plan.widen { add(words("SignalPath_Float"), "float32", dsp || plan.dsd == .Pcm ? .processed : .bitPerfect) }
        else if dsp || plan.dsd == .Pcm { add(words("SignalPath_Dither"), "\(min(camel.audio.validBits(output.type), 24))-bit", .processed) }
        else if plan.reduce || plan.resample || plan.downmix {
            add(words("SignalPath_Dither"), "\(ui.ditheredBits(bits, output.type))-bit", .processed)
        } else if lossySource, format != .Adpcm { // ADPCM decodes to integers, which reach the device unchanged
            add(words("SignalPath_Dither"), "\(bits)-bit", .lossy)
        } else if container > bits { add(words("SignalPath_Pad"), "\(bits)→\(container)-bit", .bitPerfect) }

        let reached = state
        if playback.backend == .AirPlay, !playback.receivers.empty() {
            group = Int(playback.receivers.size())
            for receiver in playback.receivers {
                add(words("SignalPath_Receiver"), described, reached, device: String(receiver.name))
                if receiver.channels != .Stereo {
                    add(words("SignalPath_OneChannel"), words(receiver.channels == .Left ? "Channels_LeftBoth" : "Channels_RightBoth"), .processed)
                }
            }
        } else if playback.backend == .HQPlayer {
            // What leaves CamelPlayer, then what HQPlayer makes of it.
            add(words("SignalPath_ToHQPlayer"), "\(mode) · \(described)", reached)
            add(words("SignalPath_HQPlayer"), playback.outputDetail.empty() ? words("SignalPath_HQPlayerProcessed") : String(playback.outputDetail),
                .processed)
            add(words("SignalPath_HQPlayerGapless"), words("SignalPath_HQPlayerRateChange"), .atTrackChanges)
        } else {
            // In a group the device the zone plays through is its clock; every other member keeps to it through drift
            // correction, so none of them is bit-perfect.
            let zones = Zones(snapshot, words), members = Array(playback.members)
            group = members.count
            add(words(playback.backend == .Network ? "SignalPath_Renderer" : "SignalPath_Device"), "\(mode) · \(described)", reached,
                device: members.first(where: \.clock).map { "\(zones.member($0.id)) · \(words("SignalPath_GroupClock"))" } ?? "")
            for member in members where !member.clock {
                let lost = member.lost.value.map { words.reason($0, String(member.detail), playback.backend) ?? words.error($0) }
                add(words("SignalPath_Device"), lost ?? words("SignalPath_DriftCorrection"), .processed, device: zones.member(member.id))
            }
        }
        if playback.backend == .Network, !snapshot.settings.network.gapless { add(words("SignalPath_GaplessOff"), "", .atTrackChanges) }
        if let level = playback.playerVolume.value {
            add(words("SignalPath_PlayerVolume"),
                playback.playerMuted ? words("SignalPath_Muted") : playback.playerVolumeDb.value.map(decibels) ?? "\(level)", reached)
        }

        note = bypassTip
        let skip: String? = switch plan.fadeSkip {
        case .RawDsd: "Crossfade_SkipRawDsd"
        case .Format: "Crossfade_SkipFormat"
        case .NoPreload: "Crossfade_SkipNoPreload"
        default: nil
        }
        // A sentence after a full-width full stop needs no space.
        if let skip { note += (note.isEmpty || note.hasSuffix("。") ? "" : " ") + words(skip) }
    }

    /// An output's mode as its driver words it ("CoreAudio exclusive · hog"), in the window's language; a Windows PC's too.
    static func mode(_ mode: String, _ words: Words) -> String {
        let known = [
            "CoreAudio shared": "Mac_ModeShared", "CoreAudio exclusive": "Mac_ModeExclusive",
            "WASAPI shared": "SignalPath_ModeShared", "WASAPI exclusive": "SignalPath_ModeExclusive",
            "event": "SignalPath_ModeEvent", "polling": "SignalPath_ModePolling",
            "WaveRT event": "KsMode_RtEvent", "WaveRT polling": "KsMode_RtPoll",
            "standard streaming": "KsMode_Standard", "native DSD": "Dsd_Native",
        ]
        return mode.components(separatedBy: " · ").map { known[$0].map { words($0) } ?? $0 }.joined(separator: " · ")
    }
}

/// The signal path over the bar: the verdict and the route, then the steps by stage, a rail joining each stage's dots.
struct SignalPathPanel: View {
    let path: SignalPath
    let words: Words
    @Environment(\.look) private var look

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                HStack(spacing: 8) {
                    Circle().fill(look.color(path.state.color)).frame(width: 10, height: 10).accessibilityHidden(true)
                    Text(path.verdict).font(TextStyle.bodyStrong.font)
                }
                Text(path.route).font(TextStyle.caption.font).foregroundStyle(secondary).padding(.leading, 18).textSelection(.enabled)
            }
            Rectangle().fill(look.color(.dividerStrokeColorDefault)).frame(height: 1)
            Grid(alignment: .topLeading, horizontalSpacing: 12, verticalSpacing: 0) {
                ForEach(Array(SignalPath.Stage.allCases.enumerated()), id: \.offset) { index, stage in
                    Text(title(stage)).font(TextStyle.caption.font).foregroundStyle(secondary)
                        .padding(EdgeInsets(top: index == 0 ? 0 : 12, leading: 0, bottom: 6, trailing: 0))
                        .accessibilityAddTraits(.isHeader)
                    let steps = path.steps.filter { $0.stage == stage }
                    if steps.isEmpty {
                        GridRow {
                            Line().stroke(rail, style: StrokeStyle(lineWidth: 2, dash: [4, 4])).frame(width: 10, height: 20)
                            Text(words("SignalPath_Unchanged")).foregroundStyle(secondary).gridCellColumns(2)
                        }
                    }
                    ForEach(Array(steps.enumerated()), id: \.offset) { place, step in
                        row(step, first: place == 0, last: place == steps.count - 1)
                    }
                }
            }
            if !path.note.isEmpty {
                Text(path.note).font(TextStyle.caption.font).foregroundStyle(secondary).textSelection(.enabled)
            }
        }
        .fixedSize(horizontal: false, vertical: true)
        .frame(width: 380, alignment: .leading)
        .padding(16)
        .accessibilityElement(children: .contain)
        .accessibilityLabel(words("SignalPath_Panel.AutomationProperties.Name"))
    }

    private var secondary: Color { look.color(.textFillColorSecondary) }
    private var rail: Color { look.color(.controlStrongStrokeColorDefault) }

    private func title(_ stage: SignalPath.Stage) -> String {
        switch stage {
        case .source: words("SignalPath_StageSource")
        case .processing: words("SignalPath_StageProcessing")
        case .output: path.group > 1 ? words("SignalPath_StageOutputGroup", "\(path.group)") : words("SignalPath_StageOutput")
        }
    }

    private func row(_ step: SignalPath.Step, first: Bool, last: Bool) -> some View {
        GridRow {
            // The rail stops short of each dot, so a ring, for a step that acts only as tracks change, stays hollow.
            VStack(spacing: 0) {
                Rectangle().fill(first ? .clear : rail).frame(width: 2, height: 5)
                dot(step.state).frame(width: 10, height: 10).help(words(step.state.key)).accessibilityHidden(true)
                if !last { Rectangle().fill(rail).frame(width: 2).frame(maxHeight: .infinity) }
            }
            .frame(width: 10)
            .gridCellUnsizedAxes(.vertical)
            Capped(width: 160) { Text(step.name) }.padding(.bottom, last ? 0 : 10)
            VStack(alignment: .leading, spacing: 0) {
                if !step.device.isEmpty { Text(step.device) }
                Text(step.detail.isEmpty ? words(step.state.key) : "\(words(step.state.key)) · \(step.detail)").foregroundStyle(secondary)
            }
            .textSelection(.enabled)
            .padding(.bottom, last ? 0 : 10)
        }
    }

    @ViewBuilder private func dot(_ state: SignalPath.State) -> some View {
        if state == .atTrackChanges { Circle().strokeBorder(look.color(state.color), lineWidth: 2) } else { Circle().fill(look.color(state.color)) }
    }

    private struct Line: Shape {
        func path(in rect: CGRect) -> Path {
            Path {
                $0.move(to: CGPoint(x: rect.midX, y: rect.minY))
                $0.addLine(to: CGPoint(x: rect.midX, y: rect.maxY))
            }
        }
    }
}
