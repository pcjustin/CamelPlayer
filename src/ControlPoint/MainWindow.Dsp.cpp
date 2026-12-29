// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "pch.h"

#include "MainWindow.xaml.h"
#include "MainWindowParts.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <utility>
#include <winrt/Microsoft.UI.Interop.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>

#include "DialogPlacement.h"
#include "FilePicker.h"
#include "SettingsPages.h"
#include "UiText.h"
#include "Common/settings/EqText.h"
#include "Common/settings/Settings.h"
#include "Common/util/Log.h"
#include "Common/platform/win/WideText.h"
#include "Engine/Dsp.h"
#include "Server/Playback/Outputs.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace camel;
using namespace camel::audio;
using ui::tr;
using namespace camel::server;

namespace winrt::CamelPlayer::implementation {

using namespace mainwindow;

namespace {

std::wstring kilohertz(uint32_t rate) {
    wchar_t text[16];
    swprintf_s(text, L"%g", rate / 1000.0);
    return text;
}

hstring impulseInfoText(const ImpulseInfo& info, uint32_t rate) {
    const wchar_t* layout = info.channels == 1   ? L"Convolution_Mono"
                            : info.channels == 2 ? L"Convolution_Stereo"
                                                 : L"Convolution_TrueStereo";
    wchar_t seconds[16];
    swprintf_s(seconds, L"%.2f", double(info.frames) / rate);
    std::wstring rates;
    for (const auto r : info.rates) rates += (rates.empty() ? L"" : L", ") + kilohertz(r);
    hstring text =
        ui::format(L"Convolution_Info", {std::wstring(tr(layout)), std::to_wstring(info.frames), seconds, kilohertz(rate)}) +
        L" " + ui::format(L"Convolution_Rates", {rates});
    if (info.converted) text = text + L" " + ui::format(L"Convolution_Converted", {kilohertz(info.sourceRate)});
    return text;
}

hstring impulseProblemText(ImpulseProblem problem) {
    switch (problem) {
    case ImpulseProblem::Layout:
        return tr(L"Convolution_Layout");
    case ImpulseProblem::TooLong:
        return tr(L"Convolution_TooLong");
    default:
        return tr(L"Convolution_Unreadable");
    }
}

} // namespace

ui::OutputKey MainWindow::dspOutput() const {
    return pages_->dspOutput.value_or(outputInUse());
}

void MainWindow::setDspOutput(const ui::OutputKey& output) {
    pages_->dspOutput = output == outputInUse() ? std::nullopt : std::optional(output);
    showDsp();
    showSettingsHeader();
}

void MainWindow::changeDsp(const std::function<void(SettingsDto&)>& change, bool final) {
    changeDspOf(dspOutput(), change, final);
}

void MainWindow::changeDspOf(const ui::OutputKey& output, const std::function<void(SettingsDto&)>& change, bool final) {
    if (!server_) return;
    changeOutput(output, change);
    showChain();
    showDspSummary();
    if (final) {
        eqTimer_.Stop();
        submitSettings();
    } else if (!eqTimer_.IsRunning()) {
        eqTimer_.Start();
    }
}

void MainWindow::OnEqToggled(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    if (populating_) return;
    changeDsp([on = EqSwitch().IsOn()](SettingsDto& s) { s.eq.enabled = on; });
    eqEditor_->show(parametersOf(dspOutput()).eq, eqRate());
}

uint32_t MainWindow::eqRate() const {
    if (!server_) return 48000;
    const auto snapshot = server_->snapshot();
    const auto shown = dspOutput();
    const auto zone = std::ranges::find(snapshot.zones, zoneId(shown.backend, shown.id), &ZoneSnapshot::id);
    const auto& playback = zone == snapshot.zones.end() ? snapshot.playback : zone->playback;
    const bool known = zone != snapshot.zones.end() || !pages_->dspOutput;
    return known && playback.output ? playback.output->sampleRate : 48000;
}

void MainWindow::showEq() {
    if (!eqEditor_) return;
    const auto eq = parametersOf(dspOutput()).eq;
    const bool wasPopulating = std::exchange(populating_, true);
    EqSwitch().IsOn(eq.enabled);
    EqPresetCombo().Items().Clear();
    int selected = -1;
    for (size_t i = 0; i < eq.presets.size(); ++i) {
        EqPresetCombo().Items().Append(box_value(ui::utf8(eq.presets[i].name)));
        if (eq.presets[i].name == eq.preset) selected = int(i);
    }
    EqPresetCombo().SelectedIndex(selected);
    pages_->deletePreset.IsEnabled(selected >= 0);
    eqEditor_->show(eq, eqRate());
    populating_ = wasPopulating;
}

void MainWindow::eqChanged(bool final) {
    changeDsp([this](SettingsDto& s) { s.eq.bands = eqEditor_->settings().bands; }, final);
}

void MainWindow::OnEqPresetChanged(Windows::Foundation::IInspectable const&, SelectionChangedEventArgs const&) {
    const int index = EqPresetCombo().SelectedIndex();
    if (populating_ || index < 0 || size_t(index) >= settings_.eq.presets.size()) return;
    changeDsp([&preset = settings_.eq.presets[size_t(index)]](SettingsDto& s) {
        s.eq.bands = preset.bands;
        s.eq.preset = preset.name;
    });
    showEq();
}

namespace {

void keepPreset(SettingsDto& s, const std::string& name, const std::vector<EqBand>& bands) {
    const auto found = std::ranges::find(s.eq.presets, name, &camel::EqPreset::name);
    if (found != s.eq.presets.end())
        found->bands = bands;
    else
        s.eq.presets.push_back({name, bands});
    s.eq.bands = bands;
    s.eq.preset = name;
}

} // namespace

winrt::fire_and_forget MainWindow::OnEqSavePresetClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    auto strong = get_strong();
    ContentDialog dialog;
    ui::placeDialog(dialog, ContentLayout().XamlRoot());
    dialog.Title(box_value(tr(L"Eq_SaveTitle")));
    TextBox name;
    name.Header(box_value(tr(L"Eq_PresetName")));
    name.Text(ui::utf8(parametersOf(dspOutput()).eq.preset));
    name.SelectAll();
    dialog.Content(name);
    dialog.PrimaryButtonText(tr(L"Eq_Save"));
    dialog.CloseButtonText(tr(L"Reset_Cancel"));
    dialog.DefaultButton(ContentDialogButton::Primary);
    if (co_await ui::showDialog(dialog) != ContentDialogResult::Primary) co_return;
    std::wstring text(name.Text());
    text.erase(0, text.find_first_not_of(L" \t"));
    text.erase(text.find_last_not_of(L" \t") + 1);
    if (text.empty()) co_return;
    changeDsp([&](SettingsDto& s) { keepPreset(s, camel::toUtf8(text), eqEditor_->settings().bands); });
    showEq();
}

void MainWindow::OnEqDeletePresetClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    const int index = EqPresetCombo().SelectedIndex();
    if (index < 0 || size_t(index) >= settings_.eq.presets.size()) return;
    changeDsp([index](SettingsDto& s) {
        s.eq.presets.erase(s.eq.presets.begin() + index);
        s.eq.preset.clear();
    });
    showEq();
}

// Back to the 5 flat bands a new EQ starts with; saved presets stay.
void MainWindow::OnEqResetClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    changeDsp([](SettingsDto& s) {
        s.eq.bands = camel::defaultEqBands();
        s.eq.preset.clear();
    });
    showEq();
}

// Equalizer APO and AutoEq ParametricEQ.txt: the filters become a preset named after the file, and the EQ turns on.
void MainWindow::OnEqImportClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    constexpr COMDLG_FILTERSPEC types[] = {{L"Equalizer APO / AutoEq", L"*.txt"}};
    const auto chosen = ui::pickFile(Microsoft::UI::GetWindowFromWindowId(AppWindow().Id()), types);
    if (!chosen) return;
    const std::filesystem::path& file = *chosen;
    std::ifstream in(file, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), {});
    camel::EqImportNotes notes;
    const auto bands = camel::parseEqualizerApo(text, &notes);
    if (bands.empty()) {
        ui::showDialog(textDialog(ContentLayout().XamlRoot(), tr(L"Eq_ImportTitle"), tr(L"Eq_ImportFailed")));
        return;
    }
    const auto name = camel::toUtf8(file.stem().wstring());
    changeDsp([&](SettingsDto& s) {
        keepPreset(s, name, bands);
        s.eq.enabled = true;
    });
    showEq();
    const auto lines = [](const std::vector<int>& numbers) {
        std::wstring text;
        for (const int number : numbers) text += (text.empty() ? L"" : L", ") + std::to_wstring(number);
        return text;
    };
    std::wstring changes;
    if (!notes.held.empty()) changes += ui::format(L"Eq_ImportHeld", {lines(notes.held)}).c_str();
    if (!notes.dropped.empty())
        changes += (changes.empty() ? L"" : L"\n\n") + std::wstring(ui::format(L"Eq_ImportDropped", {lines(notes.dropped)}));
    if (!changes.empty()) ui::showDialog(textDialog(ContentLayout().XamlRoot(), tr(L"Eq_ImportTitle"), hstring(changes)));
}

void MainWindow::OnEqExportClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    constexpr COMDLG_FILTERSPEC types[] = {{L"Equalizer APO", L"*.txt"}};
    auto shown = parametersOf(dspOutput()).eq;
    const auto name = shown.preset.empty() ? std::wstring(L"CamelPlayer EQ") : camel::toWide(shown.preset);
    const auto chosen = ui::pickFile(Microsoft::UI::GetWindowFromWindowId(AppWindow().Id()), types, true, L"txt", name + L".txt");
    if (!chosen) return;
    const std::filesystem::path& file = *chosen;
    shown.enabled = true;
    const auto text = camel::formatEqualizerApo(shown.bands, analyzeDsp(eqChain(shown), eqRate()).preampDb);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(text.data(), std::streamsize(text.size()));
    out.close();
    if (out) return;
    camel::log::warn("EQ export: cannot write %s", camel::toUtf8(file.wstring()).c_str());
    showPlaylistNotice(tr(L"Eq_ExportFailed"), hstring(file.wstring()), true);
}

// Rebuilds the signal path rows only when a step changed; snapshots arrive many times a second.
void MainWindow::showSignalPath(std::vector<PathStep> steps, size_t group) {
    if (steps == shownPath_ && group == shownPathGroup_) return;
    shownPath_ = std::move(steps);
    shownPathGroup_ = group;
    auto grid = SignalPathGrid();
    grid.Children().Clear();
    grid.RowDefinitions().Clear();
    // With nothing playing, the verdict and the route stand alone.
    const auto shown = shownPath_.empty() ? Visibility::Collapsed : Visibility::Visible;
    PathDivider().Visibility(shown);
    grid.Visibility(shown);
    if (shownPath_.empty()) return;
    const auto resources = Application::Current().Resources();
    const auto body = resources.Lookup(box_value(L"BodyTextBlockStyle")).as<Style>();
    const auto caption = resources.Lookup(box_value(L"CaptionTextBlockStyle")).as<Style>();
    const auto secondary = themeBrush(L"TextFillColorSecondaryBrush");
    const auto rail = themeBrush(L"ControlStrongStrokeColorDefaultBrush");
    // A body line is 20 px high; the 10 px dot sits in the middle of the first one.
    constexpr double dotTop = 5;
    constexpr double dotSize = 10;
    int32_t row = 0;
    const auto place = [&](FrameworkElement const& element, int32_t column, int32_t span) {
        Grid::SetRow(element, row);
        Grid::SetColumn(element, column);
        Grid::SetColumnSpan(element, span);
        grid.Children().Append(element);
    };
    const auto addRow = [&] {
        RowDefinition definition;
        definition.Height(GridLength{1, GridUnitType::Auto});
        grid.RowDefinitions().Append(definition);
    };
    for (const auto [stage, title] : {std::pair{PathStage::Source, L"SignalPath_StageSource"},
                                      {PathStage::Processing, L"SignalPath_StageProcessing"},
                                      {PathStage::Output, L"SignalPath_StageOutput"}}) {
        addRow();
        TextBlock heading;
        heading.Style(caption);
        heading.Text(stage == PathStage::Output && shownPathGroup_ > 1
                         ? ui::format(L"SignalPath_StageOutputGroup", {std::to_wstring(shownPathGroup_)})
                         : tr(title));
        heading.Foreground(secondary);
        heading.Margin({0, row == 0 ? 0.0 : 12.0, 0, 6});
        Automation::AutomationProperties::SetHeadingLevel(heading, Automation::Peers::AutomationHeadingLevel::Level2);
        place(heading, 0, 3);
        ++row;
        std::vector<const PathStep*> members;
        for (const auto& step : shownPath_)
            if (step.stage == stage) members.push_back(&step);
        // A stage without steps says so, beside a dashed rail.
        if (members.empty()) {
            addRow();
            Shapes::Line dashes;
            dashes.X1(dotSize / 2);
            dashes.X2(dotSize / 2);
            dashes.Y2(20);
            dashes.Stroke(rail);
            dashes.StrokeThickness(2);
            Media::DoubleCollection pattern;
            pattern.Append(2);
            pattern.Append(2);
            dashes.StrokeDashArray(pattern);
            TextBlock text;
            text.Style(body);
            text.Text(tr(L"SignalPath_Unchanged"));
            text.Foreground(secondary);
            text.TextWrapping(TextWrapping::Wrap);
            place(dashes, 0, 1);
            place(text, 1, 2);
            ++row;
            continue;
        }
        for (size_t i = 0; i < members.size(); ++i) {
            const auto& step = *members[i];
            const bool last = i + 1 == members.size();
            addRow();
            const wchar_t* brush = step.state == PathState::BitPerfect ? L"SystemFillColorSuccessBrush"
                                   : step.state == PathState::Lossless ? L"SystemFillColorCautionBrush"
                                   : step.state == PathState::Lossy    ? L"SystemFillColorNeutralBrush"
                                                                       : L"SystemFillColorCriticalBrush";
            const wchar_t* state = step.state == PathState::BitPerfect  ? L"Lamp_BitPerfect"
                                   : step.state == PathState::Lossless  ? L"Lamp_Lossless"
                                   : step.state == PathState::Lossy     ? L"Lamp_Lossy"
                                   : step.state == PathState::Processed ? L"Lamp_Processed"
                                                                        : L"SignalPath_StateAtTrackChanges";
            // The rail joins the dots of a stage and stops short of each dot, so a ring stays hollow.
            Grid marker;
            marker.Width(dotSize);
            if (i > 0) {
                Shapes::Rectangle above;
                above.Width(2);
                above.Height(dotTop);
                above.VerticalAlignment(VerticalAlignment::Top);
                above.Fill(rail);
                marker.Children().Append(above);
            }
            if (!last) {
                Shapes::Rectangle below;
                below.Width(2);
                below.Margin({0, dotTop + dotSize, 0, 0});
                below.Fill(rail);
                marker.Children().Append(below);
            }
            // A ring marks a step that acts only when tracks change.
            Shapes::Ellipse dot;
            dot.Width(dotSize);
            dot.Height(dotSize);
            dot.Margin({0, dotTop, 0, 0});
            dot.VerticalAlignment(VerticalAlignment::Top);
            if (step.state == PathState::AtTrackChanges) {
                dot.Stroke(themeBrush(brush));
                dot.StrokeThickness(2);
            } else {
                dot.Fill(themeBrush(brush));
            }
            ToolTipService::SetToolTip(dot, box_value(tr(state)));
            marker.Children().Append(dot);
            const Thickness gap{0, 0, 0, last ? 0.0 : 10.0};
            // A long name wraps rather than taking the detail's room.
            TextBlock name;
            name.Style(body);
            name.Text(step.name);
            name.Margin(gap);
            name.MaxWidth(160);
            name.TextWrapping(TextWrapping::Wrap);
            // The device a step plays through on a line of its own, then the state in words as well as by the dot's colour.
            TextBlock detail;
            detail.Style(body);
            const hstring words = step.detail.empty() ? tr(state) : tr(state) + L" · " + step.detail;
            if (step.device.empty()) {
                detail.Text(words);
            } else {
                Documents::Run device;
                device.Text(step.device);
                device.Foreground(themeBrush(L"TextFillColorPrimaryBrush"));
                Documents::Run rest;
                rest.Text(words);
                detail.Inlines().Append(device);
                detail.Inlines().Append(Documents::LineBreak());
                detail.Inlines().Append(rest);
            }
            detail.Margin(gap);
            detail.TextWrapping(TextWrapping::Wrap);
            detail.IsTextSelectionEnabled(true);
            detail.Foreground(secondary);
            place(marker, 0, 1);
            place(name, 1, 1);
            place(detail, 2, 1);
            ++row;
        }
    }
}

void MainWindow::OnCrossfadeSecondsChanged(NumberBox const&, NumberBoxValueChangedEventArgs const&) {
    if (populating_) return;
    settingsChanged();
    refreshShownOutput();
}

void MainWindow::showDsp() {
    if (!server_) return;
    auto& pages = *pages_;
    const auto rows = camel::server::outputRows(nativeSettings(settings_), server_->snapshot().devices);
    pages.dspChoices.clear();
    std::vector<hstring> names;
    int chosen = -1, inUse = 0;
    for (const auto& row : rows) {
        if (row.selected) inUse = int(names.size());
        if (pages.dspOutput == ui::OutputKey{row.backend, row.id}) chosen = int(names.size());
        pages.dspChoices.push_back({row.backend, row.id});
        names.push_back(row.selected ? outputMenuLabel(row) + L" (" + tr(L"Output_InUse") + L")" : outputMenuLabel(row));
    }
    if (chosen < 0) {
        pages.dspOutput.reset();
        chosen = inUse;
    }
    const auto p = parametersOf(dspOutput());
    const bool wasPopulating = std::exchange(populating_, true);
    fill(pages.dspOutputs, names, chosen);
    CrossfeedSwitch().IsOn(p.crossfeed.enabled);
    CrossfeedPresetCombo().SelectedIndex(int(p.crossfeed.preset));
    const auto [cutoff, feed] = camel::crossfeedValues(p.crossfeed);
    CrossfeedCutoffBox().Value(cutoff);
    CrossfeedFeedBox().Value(feed);
    const bool custom = p.crossfeed.preset == camel::CrossfeedPreset::Custom;
    CrossfeedCutoffBox().IsEnabled(custom);
    CrossfeedFeedBox().IsEnabled(custom);
    const bool hasFile = !p.convolution.file.empty();
    ConvolutionSwitch().IsOn(p.convolution.enabled && hasFile);
    ConvolutionSwitch().IsEnabled(hasFile);
    ConvolutionRemoveButton().IsEnabled(hasFile);
    ConvolutionFileText().Text(hasFile ? ui::utf8(p.convolution.file) : tr(L"Convolution_NoFile"));
    const auto& gain = p.replayGain;
    ReplayGainModeCombo().SelectedIndex(int(gain.mode));
    ReplayGainPreampBox().Value(gain.preampDb);
    ReplayGainNoValueBox().Value(gain.noValuePreampDb);
    ReplayGainClipSwitch().IsOn(gain.preventClipping);
    for (const Control& control :
         {Control(ReplayGainPreampBox()), Control(ReplayGainNoValueBox()), Control(ReplayGainClipSwitch())})
        control.IsEnabled(gain.mode != ReplayGainMode::Off);
    populating_ = wasPopulating;
    showEq();
    showChain();
    showDspSummary();
    if (p.convolution.file != impulseFile_ || eqRate() != impulseRate_) loadConvolution();
}

void MainWindow::showChain() {
    auto& pages = *pages_;
    const auto p = parametersOf(dspOutput());
    const bool wasPopulating = std::exchange(populating_, true);
    pages.chainGainMode.SelectedIndex(int(p.replayGain.mode));
    MonoSwitch().IsOn(p.mono);
    std::array<wchar_t, 16> preamp{};
    swprintf_s(preamp.data(), preamp.size(), L"%g", p.replayGain.preampDb);
    const bool gain = p.replayGain.mode != ReplayGainMode::Off;
    pages.chainGain->setNote(gain ? ui::format(L"Dsp_Preamp", {preamp.data()}) : hstring{});
    pages.chainGain->dim(!gain);
    pages.chainMono->dim(!p.mono);
    const auto frames = pages.chain->rowPanel().Children();
    for (size_t place = 0; place < p.dspOrder.size(); ++place) {
        const auto node = p.dspOrder[place];
        const auto& step = *std::ranges::find(pages.steps, node, &ui::ChainStep::node);
        bool on = p.eq.enabled, usable = true;
        hstring note;
        if (node == DspNode::Eq) {
            const auto bands = ui::counted(L"Dsp_Bands", int64_t(p.eq.bands.size()));
            note = p.eq.preset.empty() ? bands : ui::utf8(p.eq.preset) + L" · " + bands;
        } else if (node == DspNode::Crossfeed) {
            on = p.crossfeed.enabled;
            const auto item = CrossfeedPresetCombo().Items().GetAt(uint32_t(p.crossfeed.preset));
            const auto named = item.try_as<ComboBoxItem>();
            note = unbox_value_or<hstring>(named ? named.Content() : item, {});
        } else {
            usable = !p.convolution.file.empty();
            on = p.convolution.enabled && usable;
            note = usable ? ui::utf8(p.convolution.file) : tr(L"Convolution_NoFile");
        }
        step.use.IsOn(on);
        step.use.IsEnabled(usable);
        step.row->setNote(note);
        step.row->dim(!on);
        step.up.IsEnabled(place > 0);
        step.down.IsEnabled(place + 1 < p.dspOrder.size());
        uint32_t at = 0;
        if (frames.IndexOf(step.row->frame, at) && at != place + 1) frames.Move(at, uint32_t(place + 1));
    }
    ui::show(DspRestoreOrderButton(), p.dspOrder != camel::audio::kDefaultDspOrder);
    populating_ = wasPopulating;
}

void MainWindow::showDspSummary() {
    const auto p = parametersOf(dspOutput());
    const uint32_t rate = eqRate();
    auto chain = camel::audio::dspChain(p.eq, p.crossfeed, p.convolution, p.dspOrder, impulseRate_ == rate ? impulse_ : nullptr);
    chain.mono = p.mono;
    const bool anyOn = p.eq.enabled || p.crossfeed.enabled || p.mono || (p.convolution.enabled && !p.convolution.file.empty());
    const auto analysis = camel::audio::analyzeDsp(chain, rate);
    // The software volume and ReplayGain change the level whatever the chain does.
    const bool levelled = camel::volumeDb(p.volume) != 0.0 || p.replayGain.mode != camel::ReplayGainMode::Off;
    hstring text;
    if (!anyOn) {
        text = tr(levelled ? L"Dsp_OffLevelled" : L"Dsp_Off");
    } else if (!analysis.active) {
        text = tr(levelled ? L"Dsp_FlatLevelled" : L"Dsp_Flat");
    } else if (const double attenuation = std::round(-analysis.preampDb * 10.0) / 10.0; attenuation <= 0.0) {
        text = tr(L"Dsp_NoHeadroom");
    } else {
        std::array<wchar_t, 16> db{};
        swprintf_s(db.data(), db.size(), L"%.1f", attenuation);
        text = ui::format(L"Dsp_Headroom", {db.data()});
    }
    pages_->dspNow->setNote(text);
}

void MainWindow::moveDspNode(DspNode node, int by) {
    const auto order = parametersOf(dspOutput()).dspOrder;
    const auto from = std::ranges::find(order, node) - order.begin();
    placeDspNode(node, size_t(std::clamp<ptrdiff_t>(from + by, 0, ptrdiff_t(order.size()) - 1)));
}

void MainWindow::placeDspNode(DspNode node, size_t to) {
    DispatcherQueue().TryEnqueue([weak = get_weak(), node, to] {
        const auto self = weak.get();
        if (!self) return;
        self->changeDsp([node, to](SettingsDto& s) {
            const auto from = size_t(std::ranges::find(s.dspOrder, node) - s.dspOrder.begin());
            for (size_t i = from; i < to; ++i) std::swap(s.dspOrder[i], s.dspOrder[i + 1]);
            for (size_t i = from; i > to; --i) std::swap(s.dspOrder[i], s.dspOrder[i - 1]);
        });
        std::ranges::find(self->pages_->steps, node, &ui::ChainStep::node)->grip.Focus(FocusState::Programmatic);
    });
}

void MainWindow::pressStep(DspNode node, Input::PointerRoutedEventArgs const& e) {
    const auto panel = pages_->chain->rowPanel();
    if (!e.GetCurrentPoint(panel).Properties().IsLeftButtonPressed()) return;
    const auto order = parametersOf(dspOutput()).dspOrder;
    const auto from = size_t(std::ranges::find(order, node) - order.begin());
    pages_->drag = {.from = from, .to = from, .pressedAt = e.GetCurrentPoint(panel).Position().Y, .pressed = true};
}

void MainWindow::dragStep(DspNode node, Input::PointerRoutedEventArgs const& e) {
    constexpr double kStarts = 5;
    auto& drag = pages_->drag;
    if (!drag.pressed) return;
    const auto point = e.GetCurrentPoint(pages_->chain->rowPanel());
    if (!point.IsInContact()) return cancelStep(node, e);
    double moved = point.Position().Y - drag.pressedAt;
    if (!drag.moved && std::abs(moved) < kStarts) return;
    drag.moved = true;
    const auto order = parametersOf(dspOutput()).dspOrder;
    const auto frameAt = [&](size_t place) {
        return std::ranges::find(pages_->steps, order[place], &ui::ChainStep::node)->row->frame;
    };
    double above = 0, beneath = 0;
    drag.to = drag.from;
    for (size_t i = drag.from; i > 0; --i) {
        const double height = frameAt(i - 1).ActualHeight();
        if (-moved > above + height / 2) drag.to = i - 1;
        above += height;
    }
    for (size_t i = drag.from + 1; i < order.size(); ++i) {
        const double height = frameAt(i).ActualHeight();
        if (moved > beneath + height / 2) drag.to = i;
        beneath += height;
    }
    moved = std::clamp(moved, -above, beneath);
    const double own = frameAt(drag.from).ActualHeight();
    for (size_t i = 0; i < order.size(); ++i) {
        Media::TranslateTransform shift;
        shift.Y(i == drag.from ? moved : i > drag.from && i <= drag.to ? -own : i < drag.from && i >= drag.to ? own : 0);
        const auto frame = frameAt(i);
        frame.RenderTransform(shift);
        Canvas::SetZIndex(frame, i == drag.from ? 1 : 0);
    }
    frameAt(drag.from).Background(themeBrush(L"SolidBackgroundFillColorTertiaryBrush"));
}

void MainWindow::dropStep(DspNode node, Input::PointerRoutedEventArgs const& e) {
    const auto drag = pages_->drag;
    cancelStep(node, e);
    if (drag.moved && drag.to != drag.from) placeDspNode(node, drag.to);
}

void MainWindow::cancelStep(DspNode, Input::PointerRoutedEventArgs const&) {
    auto& drag = pages_->drag;
    if (!drag.pressed) return;
    drag.pressed = false;
    if (!drag.moved) return;
    for (const auto& step : pages_->steps) {
        step.row->frame.RenderTransform(nullptr);
        step.row->frame.ClearValue(Border::BackgroundProperty());
        Canvas::SetZIndex(step.row->frame, 0);
    }
    DispatcherQueue().TryEnqueue([weak = get_weak()] {
        if (const auto self = weak.get()) self->pages_->drag.moved = false;
    });
}

// Reads the impulse response for the playing rate off the UI thread, then shows what it holds.
winrt::fire_and_forget MainWindow::loadConvolution() {
    const auto file = parametersOf(dspOutput()).convolution.file;
    const uint32_t rate = eqRate();
    const uint64_t load = ++impulseLoads_;
    impulse_ = nullptr;
    impulseFile_ = file;
    impulseRate_ = rate;
    ConvolutionInfoText().Text(file.empty() ? hstring{} : tr(L"Convolution_Loading"));
    if (file.empty()) co_return;
    auto weak = get_weak();
    auto queue = DispatcherQueue();
    const auto server = server_;
    co_await winrt::resume_background();
    camel::audio::LoadedImpulse loaded;
    std::optional<camel::audio::ImpulseProblem> problem;
    bool unanswered = false;
    try {
        loaded = camel::audio::loadImpulse(server->readableFile(file), rate);
    } catch (const camel::audio::ImpulseError& e) {
        problem = e.problem();
        camel::log::warn("impulse response: %s", e.what());
    } catch (const std::exception& e) {
        problem = camel::audio::ImpulseProblem::Unreadable;
        unanswered = true;
        camel::log::warn("impulse response: %s", e.what());
    }
    queue.TryEnqueue([weak, load, rate, loaded, problem, unanswered] {
        auto self = weak.get();
        if (!self || load != self->impulseLoads_) return;
        if (unanswered) self->impulseFile_.clear();
        self->impulse_ = loaded.impulse;
        self->ConvolutionInfoText().Text(problem ? impulseProblemText(*problem) : impulseInfoText(loaded.info, rate));
        self->showDspSummary();
    });
}

void MainWindow::OnDspRestoreOrderClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    changeDsp([](SettingsDto& s) { s.dspOrder = camel::audio::kDefaultDspOrder; });
}

void MainWindow::OnMonoToggled(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    if (populating_) return;
    changeDsp([on = MonoSwitch().IsOn()](SettingsDto& s) { s.mono = on; });
}

void MainWindow::OnCrossfeedToggled(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    if (populating_) return;
    changeDsp([on = CrossfeedSwitch().IsOn()](SettingsDto& s) { s.crossfeed.enabled = on; });
}

void MainWindow::OnCrossfeedPresetChanged(Windows::Foundation::IInspectable const&, SelectionChangedEventArgs const&) {
    const int index = CrossfeedPresetCombo().SelectedIndex();
    if (populating_ || index < 0) return;
    changeDsp([preset = camel::CrossfeedPreset(index)](SettingsDto& s) {
        // Custom starts from the preset it replaces.
        if (preset == camel::CrossfeedPreset::Custom && s.crossfeed.preset != preset)
            std::tie(s.crossfeed.cutoffHz, s.crossfeed.feedDb) = camel::crossfeedValues(s.crossfeed);
        s.crossfeed.preset = preset;
    });
    showDsp();
}

void MainWindow::OnCrossfeedValueChanged(NumberBox const&, NumberBoxValueChangedEventArgs const&) {
    const double cutoff = CrossfeedCutoffBox().Value(), feed = CrossfeedFeedBox().Value();
    if (populating_ || std::isnan(cutoff) || std::isnan(feed)) return;
    changeDsp([cutoff, feed](SettingsDto& s) {
        s.crossfeed.cutoffHz = uint32_t(std::clamp(std::lround(cutoff), long(camel::CrossfeedSettings::kMinCutoffHz),
                                                   long(camel::CrossfeedSettings::kMaxCutoffHz)));
        s.crossfeed.feedDb =
            std::clamp(std::round(feed * 10) / 10, camel::CrossfeedSettings::kMinFeedDb, camel::CrossfeedSettings::kMaxFeedDb);
    });
}

void MainWindow::OnConvolutionToggled(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    if (populating_) return;
    changeDsp([on = ConvolutionSwitch().IsOn()](SettingsDto& s) { s.convolution.enabled = on; });
}

// A Control point sends the file to the Server, which keeps it in its data folder (docs/Plan.md §17.8).
winrt::fire_and_forget MainWindow::OnConvolutionChooseClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    auto strong = get_strong();
    const hstring types = tr(L"Convolution_FileTypes");
    const COMDLG_FILTERSPEC filter[] = {{types.c_str(), L"*.wav;*.zip"}};
    const auto chosen = ui::pickFile(Microsoft::UI::GetWindowFromWindowId(AppWindow().Id()), filter);
    if (!chosen) co_return;
    const auto server = server_;
    const auto output = dspOutput();
    const auto& file = *chosen; // in this coroutine's frame, so it outlives the co_await
    winrt::apartment_context foreground;
    ConvolutionInfoText().Text(tr(L"Convolution_Loading"));
    co_await winrt::resume_background();
    std::string kept;
    try {
        kept = server->keepFile(file);
    } catch (const std::exception& e) {
        camel::log::warn("impulse response: %s", e.what());
    }
    co_await foreground;
    if (kept.empty()) {
        ConvolutionInfoText().Text(tr(L"Convolution_NotSent"));
        co_return;
    }
    changeOutput(output, [&](SettingsDto& s) {
        s.convolution.file = kept;
        s.convolution.enabled = true;
    });
    submitSettings();
    showDsp();
}

void MainWindow::OnConvolutionRemoveClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    changeDsp([](SettingsDto& s) { s.convolution = {}; });
    showDsp();
}

// The playback-bar DSP button: each node on or off, the EQ presets, and the DSP settings.
void MainWindow::OnDspMenuOpening(Windows::Foundation::IInspectable const&, Windows::Foundation::IInspectable const&) {
    auto items = DspMenu().Items();
    items.Clear();
    const auto toggle = [&](camel::audio::DspNode node, bool on, bool available, auto flip) {
        ToggleMenuFlyoutItem item;
        item.Text(tr(dspNodeKey(node)));
        item.IsChecked(on);
        item.IsEnabled(available);
        item.Click([this, flip](auto&&, auto&&) {
            flip();
            applySettingsNow();
        });
        items.Append(item);
    };
    toggle(camel::audio::DspNode::Mono, settings_.mono, true, [this] { settings_.mono = !settings_.mono; });
    items.Append(MenuFlyoutSeparator());
    // Not a command, so not enabled, but read as text: the disabled colour is about 3:1.
    MenuFlyoutItem forOutput;
    forOutput.Text(ui::format(L"Dsp_MenuForOutput", {std::wstring(dspOutputLabel_)}));
    forOutput.IsEnabled(false);
    forOutput.Resources().Insert(box_value(L"MenuFlyoutItemForegroundDisabled"), themeBrush(L"TextFillColorSecondaryBrush"));
    items.Append(forOutput);
    items.Append(MenuFlyoutSeparator());
    for (const auto node : settings_.dspOrder) {
        switch (node) {
        case camel::audio::DspNode::Eq:
            toggle(node, settings_.eq.enabled, true, [this] { settings_.eq.enabled = !settings_.eq.enabled; });
            break;
        case camel::audio::DspNode::Crossfeed:
            toggle(node, settings_.crossfeed.enabled, true,
                   [this] { settings_.crossfeed.enabled = !settings_.crossfeed.enabled; });
            break;
        case camel::audio::DspNode::Convolution:
            toggle(node, settings_.convolution.enabled && !settings_.convolution.file.empty(),
                   !settings_.convolution.file.empty(),
                   [this] { settings_.convolution.enabled = !settings_.convolution.enabled; });
            break;
        case camel::audio::DspNode::Mono:
            break;
        }
    }
    MenuFlyoutSubItem replayGain;
    replayGain.Text(tr(L"Settings_ReplayGain/Text"));
    constexpr const wchar_t* kModes[] = {L"Settings_ReplayGainOff/Content", L"Settings_ReplayGainTrack/Content",
                                         L"Settings_ReplayGainAlbum/Content", L"Settings_ReplayGainAuto/Content"};
    for (int mode = 0; std::cmp_less(mode, std::size(kModes)); ++mode) {
        RadioMenuFlyoutItem item;
        item.Text(tr(kModes[mode]));
        item.GroupName(L"ReplayGainModes");
        item.IsChecked(int(settings_.replayGain.mode) == mode);
        item.Click([this, mode](auto&&, auto&&) {
            settings_.replayGain.mode = camel::ReplayGainMode(mode);
            applySettingsNow();
        });
        replayGain.Items().Append(item);
    }
    ToggleMenuFlyoutItem crossfade;
    crossfade.Text(tr(L"Settings_Crossfade/Text"));
    crossfade.IsChecked(settings_.crossfade.enabled);
    crossfade.Click([this](auto&&, auto&&) {
        settings_.crossfade.enabled = !settings_.crossfade.enabled;
        applySettingsNow();
    });
    items.Append(MenuFlyoutSeparator());
    items.Append(crossfade);
    items.Append(replayGain);
    if (!settings_.eq.presets.empty()) {
        MenuFlyoutSubItem presets;
        presets.Text(tr(L"Dsp_MenuEqPresets"));
        for (const auto& preset : settings_.eq.presets) {
            RadioMenuFlyoutItem item;
            item.Text(ui::utf8(preset.name));
            item.GroupName(L"EqPresets");
            item.IsChecked(preset.name == settings_.eq.preset);
            item.Click([this, name = preset.name](auto&&, auto&&) {
                const auto found = std::ranges::find(settings_.eq.presets, name, &camel::EqPreset::name);
                if (found == settings_.eq.presets.end()) return;
                settings_.eq.bands = found->bands;
                settings_.eq.preset = name;
                applySettingsNow();
            });
            presets.Items().Append(item);
        }
        items.Append(MenuFlyoutSeparator());
        items.Append(presets);
    }
    items.Append(MenuFlyoutSeparator());
    MenuFlyoutItem open;
    open.Text(tr(L"Dsp_MenuSettings"));
    open.Click([this](auto&&, auto&&) {
        pages_->dspOutput.reset();
        openSettings(ui::SettingsPlace::Dsp);
    });
    items.Append(open);
}

} // namespace winrt::CamelPlayer::implementation
