// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "pch.h"

#include "MainWindow.xaml.h"
#include "MainWindowParts.h"

#include <algorithm>
#include <cmath>
#include <ranges>
#include <set>
#include <utility>

#include "DialogPlacement.h"
#include "OutputControls.h"
#include "SettingsPages.h"
#include "UiText.h"
#include "Common/Version.h"
#include "Common/platform/win/StartWithWindows.h"
#include "Common/platform/win/WideText.h"
#include "Common/settings/Settings.h"
#include "Server/Playback/Outputs.h"
#include "Server/Remote/RemoteServer.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace camel;
using namespace camel::audio;
using namespace camel::server;
using Automation::AutomationProperties;
using ui::RowParts;
using ui::SettingsOwner;
using ui::SettingsPlace;
using ui::tr;

namespace winrt::CamelPlayer::implementation {

using namespace mainwindow;

namespace {

constexpr double kNarrowest = 680;
constexpr auto kLit = std::chrono::milliseconds(2400);
constexpr size_t kMostHits = 40;

std::shared_ptr<ui::SettingGroup> addGroup(ui::SettingsPages& pages, ui::SettingsPage& page, hstring const& title,
                                           SettingsOwner owner = SettingsOwner::None, hstring const& foldedNote = {}) {
    auto group = std::make_shared<ui::SettingGroup>(pages.styles, title, foldedNote);
    group->owner = owner;
    page.groups.push_back(group);
    page.body.Children().Append(group->element());
    return group;
}

ui::SettingsPage& addPage(ui::SettingsPages& pages, SettingsPlace place, hstring const& title, SettingsOwner owner,
                          hstring const& note = {}, std::optional<SettingsPlace> up = {}) {
    auto& page = pages.pages[place];
    page.title = title;
    page.note = note;
    page.up = up;
    page.owner = owner;
    return page;
}

RowParts line(hstring const& title, std::vector<FrameworkElement> controls = {}, hstring const& note = {}) {
    RowParts parts;
    parts.title = title;
    parts.note = note;
    parts.controls = std::move(controls);
    return parts;
}

RowParts folded(hstring const& title, std::vector<FrameworkElement> controls, hstring const& note) {
    auto parts = line(title, std::move(controls), note);
    parts.folds = true;
    return parts;
}

RowParts detailed(RowParts parts, std::vector<FrameworkElement> details) {
    parts.details = std::move(details);
    return parts;
}

RowParts opening(hstring const& title, std::function<void()> open, hstring const& note = {}) {
    auto parts = line(title, {}, note);
    parts.open = std::move(open);
    return parts;
}

Button textButton(hstring const& text, std::function<void()> click) {
    Button button;
    button.Content(box_value(text));
    button.Click([click = std::move(click)](auto&&, auto&&) { click(); });
    return button;
}

FrameworkElement below(Panel const& panel) {
    panel.Margin(ThicknessHelper::FromLengths(0, 10, 0, 0));
    return panel;
}

void choices(ComboBox const& combo, std::initializer_list<const wchar_t*> keys) {
    for (const auto* key : keys) combo.Items().Append(box_value(tr(key)));
}

MenuFlyoutItem menuItem(hstring const& text, std::function<void()> click) {
    MenuFlyoutItem item;
    item.Text(text);
    item.Click([click = std::move(click)](auto&&, auto&&) { click(); });
    return item;
}

const wchar_t* categoryGlyph(SettingsPlace place) {
    switch (place) {
    case SettingsPlace::Library:
        return L"\xE8F1";
    case SettingsPlace::Outputs:
        return L"\xE7F5";
    case SettingsPlace::Playback:
        return L"\xE768";
    case SettingsPlace::Dsp:
        return L"\xE7F6";
    case SettingsPlace::Interface:
        return L"\xE771";
    case SettingsPlace::Connections:
        return L"\xE977";
    default:
        return L"\xE946";
    }
}

SettingsPlace categoryOf(SettingsPlace place) {
    switch (place) {
    case SettingsPlace::Output:
        return SettingsPlace::Outputs;
    case SettingsPlace::ReplayGain:
    case SettingsPlace::Eq:
    case SettingsPlace::Crossfeed:
    case SettingsPlace::Convolution:
        return SettingsPlace::Dsp;
    case SettingsPlace::Hotkeys:
        return SettingsPlace::Interface;
    default:
        return place;
    }
}

template <class T> T keptStyle(FrameworkElement const& holder, const wchar_t* key) {
    return holder.Resources().Lookup(box_value(key)).as<T>();
}

void onceLoaded(FrameworkElement const& element, const std::function<void()>& then) {
    element.UpdateLayout();
    if (element.IsLoaded()) return then();
    const auto token = std::make_shared<event_token>();
    *token = element.Loaded([token, then](IInspectable const& sender, auto&&) {
        const auto run = then;
        sender.as<FrameworkElement>().Loaded(*token);
        run();
    });
}

} // namespace

void MainWindow::buildSettings() {
    pages_ = std::make_unique<ui::SettingsPages>();
    auto& pages = *pages_;
    SettingsControls().Children().Clear();
    const auto panel = SettingsPanel();
    pages.styles = {keptStyle<Style>(panel, L"SettingRowStyle"),     keptStyle<Style>(panel, L"SettingsCardStyle"),
                    keptStyle<Style>(panel, L"SettingTitleStyle"),   keptStyle<Style>(panel, L"SettingNoteStyle"),
                    keptStyle<Style>(panel, L"SettingHeadingStyle"), keptStyle<Style>(panel, L"SettingOpenerStyle"),
                    keptStyle<Style>(panel, L"SettingBadgeStyle")};
    addLibraryPage();
    addOutputsPage();
    addOutputPage();
    addPlaybackPage();
    addDspPage();
    addDspNodePages();
    addInterfacePage();
    addConnectionsPage();
    addAboutPage();
    for (auto& [place, page] : pages.pages)
        for (const auto& group : page.groups) group->settle();
    for (size_t i = 0; i < ui::kSettingsCategories; ++i) {
        const auto place = SettingsPlace(i);
        FontIcon icon;
        icon.Glyph(categoryGlyph(place));
        icon.FontSize(16);
        TextBlock name;
        name.Text(pages.pages[place].title);
        name.TextWrapping(TextWrapping::Wrap);
        StackPanel item;
        item.Orientation(Orientation::Horizontal);
        item.Spacing(12);
        item.Children().Append(icon);
        item.Children().Append(name);
        AutomationProperties::SetName(item, name.Text());
        SettingsList().Items().Append(item);
        pages.categories.push_back(name);
    }
    AutomationProperties::SetName(SettingsList(), tr(L"Settings_Title/Text"));
    AutomationProperties::SetName(SettingsResults(), tr(L"Settings_Search"));
    SettingsSearchBox().PlaceholderText(tr(L"Settings_Search"));
    AutomationProperties::SetName(SettingsSearchBox(), tr(L"Settings_Search"));
    pages.lightTimer = DispatcherQueue().CreateTimer();
    pages.lightTimer.Interval(kLit);
    pages.lightTimer.IsRepeating(false);
    pages.lightTimer.Tick([this](auto&&, auto&&) {
        if (const auto frame = pages_->lit.get()) frame.ClearValue(Border::BackgroundProperty());
    });
    showSettingsPlace(SettingsPlace::Library);
}

void MainWindow::addReset(ui::SettingsPage& page, const std::function<void()>& then, const wchar_t* textKey) {
    const auto text = tr(textKey);
    const auto question = ui::format(L"Reset_PageQuestion", {std::wstring(page.title)});
    const auto reset = textButton(tr(L"Reset_Button/Content"), [this, question, text, then] { askReset(question, text, then); });
    const auto title = ui::format(L"Reset_Page", {std::wstring(page.title)});
    AutomationProperties::SetName(reset, title);
    addGroup(*pages_, page, {})->row(line(title, {reset}, text));
}

winrt::fire_and_forget MainWindow::askReset(hstring title, hstring text, std::function<void()> then) {
    auto strong = get_strong();
    auto dialog = textDialog(ContentLayout().XamlRoot(), title, text);
    dialog.PrimaryButtonText(tr(L"Reset_Confirm"));
    dialog.CloseButtonText(tr(L"Reset_Cancel"));
    dialog.DefaultButton(ContentDialogButton::Close);
    if (co_await ui::showDialog(dialog) == ContentDialogResult::Primary) then();
}

void MainWindow::resetSettings(camel::SettingsPage page) {
    settings_ = settingsDto(camel::resetPage(nativeSettings(settings_), page));
    applySettingsNow();
}

void MainWindow::addLibraryPage() {
    auto& pages = *pages_;
    auto& page = addPage(pages, SettingsPlace::Library, tr(L"Settings_Library/Text"), SettingsOwner::Controlled);
    pages.folders = addGroup(pages, page, tr(L"Settings_Folders"));
    pages.folders->after(below(ui::wrappingRow({AddFolderButton(), ScanNowButton()})));
    ScanText().Margin(ThicknessHelper::FromLengths(0, 6, 0, 0));
    pages.folders->after(ScanText());

    const auto scanning = addGroup(pages, page, tr(L"Settings_ScanningAnalysis"));
    scanning->row(folded(tr(L"Settings_ScanSpeed/Header"), {ScanSpeedCombo()}, tr(L"Settings_ScanSpeedNote/Text")));
    scanning->row(line(tr(L"Settings_Waveform/OnContent"), {WaveformSwitch()}));
    choices(AnalysisWhenCombo(), {L"Settings_AnalysisAnyTime/OnContent", L"Settings_AnalysisAnyTime/OffContent"});
    scanning->row(folded(tr(L"Settings_AnalysisAnyTime/Header"), {AnalysisWhenCombo()}, tr(L"Settings_AnalysisNote/Text")));
    TextBlock dash;
    dash.Text(L"–");
    AutomationProperties::SetName(AnalysisFromPicker(), tr(L"Settings_AnalysisFrom/Header"));
    AutomationProperties::SetName(AnalysisToPicker(), tr(L"Settings_AnalysisTo/Header"));
    pages.analysisHours = &scanning->row(line(tr(L"Settings_AnalysisHours"), {AnalysisFromPicker(), dash, AnalysisToPicker()}));

    pages.fileCheck = addGroup(pages, page, tr(L"FileCheck_Header/Text"));
    pages.fileCheck->row(detailed(folded(tr(L"FileCheck_Now"), {FileCheckButton()}, tr(L"FileCheck_Note/Text")),
                                  {FileCheckText(), FileCheckBar()}));
    pages.fileCheck->row(line(tr(L"FileCheck_Monthly/Header"), {FileCheckMonthlySwitch()}));
    pages.fileCheck->body(FileProblemList());
    pages.fileCheck->allow(false);

    const auto upkeep = addGroup(pages, page, tr(L"Settings_Upkeep"));
    const auto resetButton = [this](const wchar_t* kind, const wchar_t* textKey, hstring const& name) {
        Button button;
        button.Content(box_value(tr(textKey)));
        button.Tag(box_value(hstring(kind)));
        button.Click({this, &MainWindow::OnResetClick});
        AutomationProperties::SetName(button, tr(textKey) + L", " + name);
        return button;
    };
    const auto upkeepRow = [&](const wchar_t* kind, const wchar_t* titleKey, const wchar_t* noteKey, const wchar_t* buttonKey) {
        const auto title = tr(titleKey);
        upkeep->row(line(title, {resetButton(kind, buttonKey, title)}, tr(noteKey)));
    };
    upkeepRow(L"library", L"Reset_LibraryTitle/Text", L"Reset_LibraryText/Text", L"Reset_RebuildButton/Content");
    upkeepRow(L"covers", L"Reset_CoversTitle/Text", L"Reset_CoversText/Text", L"Reset_ClearButton/Content");
    upkeepRow(L"statistics", L"Reset_StatisticsTitle/Text", L"Reset_StatisticsText/Text", L"Reset_Button/Content");
    addReset(
        page,
        [this] {
            resetSettings(camel::SettingsPage::Library);
            if (FileCheckMonthlySwitch().IsOn()) FileCheckMonthlySwitch().IsOn(false);
        },
        L"Reset_LibraryPageText");
}

void MainWindow::showLibraryFolders() {
    auto& folders = *pages_->folders;
    folders.clearRows();
    for (const auto& root : roots_) {
        const auto name = std::wstring(ui::utf8(root.name));
        std::wstring title = name;
        if (root.oneAtATime) title += L" (" + std::wstring(tr(L"Settings_OneAtATimeMark")) + L")";
        if (!root.online) title += L" (" + std::wstring(tr(L"Settings_FolderOffline")) + L")";
        MenuFlyout menu;
        if (server_ && server_->serves("oneAtATime")) {
            ToggleMenuFlyoutItem oneAtATime;
            oneAtATime.Text(tr(L"Settings_OneAtATime/Header"));
            oneAtATime.IsChecked(root.oneAtATime);
            oneAtATime.Click([this, id = root.id, on = !root.oneAtATime](auto&&, auto&&) { readOneAtATime(id, on); });
            menu.Items().Append(oneAtATime);
            menu.Items().Append(menuItem(tr(L"Settings_WhatIsThis"), [this] {
                auto dialog = textDialog(ContentLayout().XamlRoot(), tr(L"Settings_OneAtATime/Header"),
                                         tr(L"Settings_OneAtATimeNote/Text"));
                ui::showDialog(dialog);
            }));
            menu.Items().Append(MenuFlyoutSeparator());
        }
        menu.Items().Append(menuItem(tr(L"Settings_RemoveFolder/Content") + L"…", [this, root] { removeFolder(root); }));
        const auto more = ui::iconButton(L"\xE712", ui::format(L"Output_ButtonOn", {std::wstring(tr(L"Output_More")), name}),
                                         tr(L"Output_More"));
        more.Flyout(menu);
        auto parts = line(hstring(title), {more}, ui::utf8(root.location));
        parts.key = to_hstring(root.id);
        parts.words = tr(L"Settings_OneAtATime/Header") + L" " + tr(L"Settings_RemoveFolder/Content");
        folders.row(std::move(parts));
    }
    folders.settle();
}

void MainWindow::addOutputsPage() {
    auto& pages = *pages_;
    auto& page = addPage(pages, SettingsPlace::Outputs, tr(L"Settings_Outputs/Text"), SettingsOwner::Controlled,
                         tr(L"Settings_OutputsNote/Text"));
    page.body.Children().Append(FirewallNotice());
    page.body.Children().Append(pages.outputList);
    pages.refresh = addGroup(pages, page, {});
    pages.refresh->row(
        line(tr(L"Settings_Refresh/Content"), {RefreshDevicesRing(), RefreshDevicesButton()}, tr(L"Settings_RefreshNote")));
    addReset(
        page,
        [this] {
            auto settings = nativeSettings(settings_);
            camel::server::resetOutputs(settings, server_->snapshot().devices);
            settings_ = settingsDto(settings);
            applySettingsNow();
        },
        L"Reset_OutputsPageText");
    pages.outputsReset = page.groups.back();
}

void MainWindow::addOutputPage() {
    auto& pages = *pages_;
    auto& page = addPage(pages, SettingsPlace::Output, {}, SettingsOwner::Controlled, {}, SettingsPlace::Outputs);
    const auto everywhere = [](Backend) { return true; };
    const auto grouped = [&](hstring const& title, std::function<bool(Backend)> of, hstring const& foldedNote = {}) {
        auto group = addGroup(pages, page, title, SettingsOwner::None, foldedNote);
        pages.outputGroups.emplace_back(group, std::move(of));
        return group;
    };

    pages.status = addGroup(pages, page, tr(L"Settings_Status/Text"));
    pages.statusIdle = &pages.status->row(line(tr(L"Status_Idle")));
    const std::pair<const wchar_t*, TextBlock> values[] = {{L"Status_Output/Text", StatusOutputText()},
                                                           {L"Status_Mode/Text", StatusModeText()},
                                                           {L"Status_Buffer/Text", StatusBufferText()},
                                                           {L"Status_Underruns/Text", StatusUnderrunText()},
                                                           {L"Status_Details/Text", StatusDetailText()}};
    for (const auto& [key, value] : values) pages.statusRows.push_back(&pages.status->row(line(tr(key), {value})));
    pages.status->after(StatusNotices());

    const auto volume = grouped(tr(L"Settings_VolumeAndChanges"), everywhere);
    pages.volume = &volume->row(line(tr(L"Settings_VolumeMode/Header"), {VolumeModeCombo()}));
    choices(AutoplayCombo(), {L"Settings_Autoplay/OnContent", L"Settings_Autoplay/OffContent"});
    volume->row(line(tr(L"Settings_Autoplay/Header"), {AutoplayCombo()}));
    choices(AutoplayPickCombo(), {L"Settings_AutoplayPick/SimilarContent", L"Settings_AutoplayPick/RandomContent"});
    volume->row(line(tr(L"Settings_AutoplayPick/Header"), {AutoplayPickCombo()}));
    volume->row(folded(tr(L"Settings_Crossfade/Text"), {CrossfadeSwitch()}, tr(L"Settings_CrossfadeNote/Text")));
    volume->row(line(tr(L"Settings_CrossfadeSeconds/Header"), {CrossfadeSecondsBox()}));

    const auto dsp = grouped(tr(L"Output_Dsp"), everywhere);
    pages.dspSetUp = &dsp->row(opening(tr(L"Output_DspSetUp"), [this] {
        setDspOutput(*pages_->output);
        showSettingsPlace(SettingsPlace::Dsp, {}, hstring{});
    }));
    pages.copyDsp = Button();
    pages.copyDsp.Content(box_value(tr(L"Output_CopyDspChoose")));
    AutomationProperties::SetName(pages.copyDsp, tr(L"Output_CopyDspFrom") + L", " + tr(L"Output_CopyDspChoose"));
    pages.copyDspMenu = MenuFlyout();
    pages.copyDsp.Flyout(pages.copyDspMenu);
    dsp->row(line(tr(L"Output_CopyDspFrom"), {pages.copyDsp}));
    dsp->row(line(tr(L"Output_DspAllOff"), {textButton(tr(L"Output_DspAllOff"), [this] {
                      setOutputPageDsp(camel::switchedOff(camel::outputDsp(nativeSettings(parametersOf(*pages_->output)))));
                  })}));

    const auto airplay = grouped(tr(L"Output_ChannelsAndConversion"), [](Backend b) { return b == Backend::AirPlay; });
    pages.airplayChannels = &airplay->row(
        folded(tr(L"Settings_AirPlayChannels/Header"), {AirPlayChannelsCombo()}, tr(L"Settings_AirPlayChannelsNote/Text")));
    airplay->row(line(tr(L"Output_AirPlayQuality"), {ResampleQualityCombo()}, tr(L"Output_AirPlayQualityNote")));

    const auto hqplayer = grouped(tr(L"Output_Format"), [](Backend b) { return b == Backend::HQPlayer; });
    hqplayer->row(line(tr(L"Settings_DsdOutput/Header"), {HQPlayerDsdCombo()}));
    hqplayer->row(line(tr(L"Settings_DsdPcmRate/Header"), {HQPlayerDsdRateCombo()}));

    for (const auto backend : {Backend::Wasapi, Backend::Asio, Backend::Ks, Backend::CoreAudio, Backend::Network}) {
        const auto here = [backend](Backend b) { return b == backend; };
        const auto rate = rateControls(*this, backend);
        const auto when = [backend](RowParts parts, bool RateRules::* rule) {
            parts.shownWith = [backend, rule](const SettingsDto& s) { return rateRules(s, backend).*rule; };
            return parts;
        };
        const auto format = grouped(tr(L"Output_Format"), here);
        if (backend == Backend::Wasapi) {
            format->row(line(tr(L"Settings_WasapiShare/Header"), {WasapiShareCombo()}));
            format->row(line(tr(L"Settings_WasapiSharedQuality/Header"), {WasapiSharedQualityCombo()}));
            format->row(line(tr(L"Settings_WasapiMode/Header"), {WasapiModeCombo()}));
            format->row(line(tr(L"Settings_SampleFormat/Header"), {WasapiFormatCombo()}));
        } else if (backend == Backend::CoreAudio) {
            format->row(line(tr(L"Settings_WasapiShare/Header"), {CoreAudioShareCombo()}));
            format->row(line(tr(L"Settings_WasapiSharedQuality/Header"), {CoreAudioSharedQualityCombo()}));
        } else if (backend == Backend::Asio) {
            format->row(line(tr(L"Settings_AsioPanel/Content"), {AsioPanelButton()}));
            format->row(line(tr(L"Settings_AsioLeft/Header"), {AsioLeftBox()}));
            format->row(line(tr(L"Settings_AsioRight/Header"), {AsioRightBox()}));
        } else if (backend == Backend::Ks) {
            format->row(line(tr(L"Settings_KsMode/Header"), {KsModeCombo()}, tr(L"Settings_KsNote/Text")));
            format->row(line(tr(L"Settings_SampleFormat/Header"), {KsFormatCombo()}));
        }
        format->row(line(tr(L"Settings_FixedRate/Header"), {rate.rate}, tr(L"Settings_FixedRate/Description")));
        format->row(when(line(tr(L"Settings_UpsamplingMultiple/Header"), {rate.multiple}), &RateRules::multiple));
        format->row(line(tr(L"Settings_MaxPcmRate/Header"), {rate.maxRate}, tr(L"Settings_MaxPcmRate/Description")));
        if (backend == Backend::Network) {
            format->row(line(tr(L"Settings_NetworkBits/Header"), {NetworkBitsCombo()}));
            auto gapless =
                folded(tr(L"Settings_NetworkGapless/Header"), {NetworkGaplessSwitch()}, tr(L"Settings_NetworkGaplessNote/Text"));
            gapless.words = tr(L"Settings_NetworkGapless/OnContent");
            format->row(std::move(gapless));
        }

        const auto dsd = grouped(L"DSD", here);
        dsd->row(line(tr(L"Settings_DsdOutput/Header"), {rate.dsd}));
        dsd->row(line(tr(L"Settings_DsdPcmRate/Header"), {rate.dsdRate}));
        dsd->row(line(tr(L"Settings_MaxDsdRate/Header"), {rate.maxDsd}, tr(L"Settings_MaxDsdRate/Description")));
        dsd->row(line(tr(L"Settings_DsdUpsampling/Header"), {rate.dsdUpsampling}));
        dsd->row(when(line(tr(L"Settings_DsdUpsamplingMultiple/Header"), {rate.dsdMultiple}), &RateRules::dsdMultiple));
        dsd->row(when(line(tr(L"Settings_PcmAsDsd/OnContent"), {rate.pcmAsDsd}), &RateRules::upsampling));
        dsd->row(when(line(tr(L"Settings_Modulator/Header"), {rate.modulator}), &RateRules::upsampling));
        dsd->row(when(line(tr(L"Settings_PcmDsdRate/Header"), {rate.pcmDsdRate}), &RateRules::pcmAsDsd));
        dsd->row(line(tr(L"Settings_DspOnDsd/OnContent"), {rate.dspOnDsd}));

        const auto advanced = grouped(tr(L"Output_Advanced"), here, tr(L"Output_AdvancedNote"));
        advanced->row(line(tr(L"Settings_FilterQuality/Header"), {rate.quality}));
        advanced->row(line(tr(L"Settings_FilterPhase/Header"), {rate.phase}));
        advanced->row(line(tr(L"Settings_FilterPassband/Header"), {rate.passband}));
        const auto scheduling = [&](ComboBox const& task, ComboBox const& priority) {
            advanced->row(line(tr(L"Settings_MmcssTask/Header"), {task}));
            advanced->row(line(tr(L"Settings_MmcssPriority/Header"), {priority}));
        };
        if (backend == Backend::Wasapi) {
            advanced->row(line(tr(L"Settings_Period/Header"), {WasapiPeriodCombo()}));
            advanced->row(line(tr(L"Settings_PeriodMs/Header"), {WasapiPeriodBox()}));
            advanced->row(line(tr(L"Settings_PollBuffer/Header"), {WasapiPollBufferBox()}));
            scheduling(WasapiMmcssTaskCombo(), WasapiMmcssPriorityCombo());
        } else if (backend == Backend::Asio) {
            advanced->row(line(tr(L"Settings_AsioBuffer/Header"), {AsioBufferBox()}));
        } else if (backend == Backend::Ks) {
            advanced->row(line(tr(L"Settings_KsBuffer/Header"), {KsBufferBox()}));
            advanced->row(line(tr(L"Settings_KsPacketCount/Header"), {KsPacketCountBox()}));
            advanced->row(line(tr(L"Settings_KsPacketMs/Header"), {KsPacketMsBox()}));
            scheduling(KsMmcssTaskCombo(), KsMmcssPriorityCombo());
        }
        advanced->row(line(tr(L"Settings_Predecode/Header"), {rate.predecode}, tr(L"Settings_Predecode/Description")));
        advanced->row(line(tr(L"Settings_FormatSilence/Header"), {rate.silence}));
        advanced->row(line(tr(L"Settings_ReleaseAfterPause/Header"), {rate.release}));
        if (!isLocalOutput(backend)) continue;
        NumberBox delay;
        delay.Minimum(-SavedOutput::kMaxGroupDelayMs);
        delay.Maximum(SavedOutput::kMaxGroupDelayMs);
        delay.SpinButtonPlacementMode(NumberBoxSpinButtonPlacementMode::Compact);
        delay.ValueChanged([this](NumberBox const& box, auto&&) {
            if (populating_ || std::isnan(box.Value()) || !pages_->output) return;
            const auto ms = int32_t(std::lround(box.Value()));
            changeOutputs([&](Settings& s, const DeviceCatalog&) {
                camel::server::setGroupDelay(s, pages_->output->backend, pages_->output->id, ms);
            });
        });
        advanced->row(line(tr(L"Output_GroupDelay"), {delay}, tr(L"Output_GroupDelayNote")));
        pages.groupDelays.emplace(backend, delay);
    }

    const auto reset = grouped({}, everywhere);
    const auto button = textButton(tr(L"Reset_Button/Content"), [this] {
        const auto output = *pages_->output;
        askReset(ui::format(L"Reset_PageQuestion", {std::wstring(labelOf(output))}), tr(L"Reset_OutputText"), [this, output] {
            auto settings = nativeSettings(settings_);
            camel::server::resetOutput(settings, output.backend, output.id, server_->snapshot().devices);
            settings_ = settingsDto(settings);
            applySettingsNow();
        });
    });
    AutomationProperties::SetName(button, tr(L"Reset_Output"));
    reset->row(line(tr(L"Reset_Output"), {button}, tr(L"Reset_OutputNote")));
}

void MainWindow::addPlaybackPage() {
    auto& pages = *pages_;
    auto& page = addPage(pages, SettingsPlace::Playback, tr(L"Settings_Playback/Text"), SettingsOwner::Controlled,
                         tr(L"Settings_PlaybackNote"));
    const auto unsupported = addGroup(pages, page, tr(L"Settings_Unsupported"));
    unsupported->row(line(tr(L"Settings_Convert/Header"), {ConvertCombo()}));
    unsupported->row(line(tr(L"Settings_ConvertDsd/Header"), {ConvertDsdCombo()}));
    const auto queue = addGroup(pages, page, tr(L"Settings_Queue"));
    choices(FolderPlaysOnCombo(), {L"Settings_FolderPlaysOn/OffContent", L"Settings_FolderPlaysOn/OnContent"});
    queue->row(line(tr(L"Settings_FolderPlaysOn/Header"), {FolderPlaysOnCombo()}));
    pages.perOutput = &queue->row(
        opening(tr(L"Settings_PerOutput"), [this] { showSettingsPlace(SettingsPlace::Output, outputInUse(), hstring{}); }, L" "));
    addReset(page, [this] { resetSettings(camel::SettingsPage::Playback); }, L"Reset_PlaybackPageText");
}

void MainWindow::addDspPage() {
    auto& pages = *pages_;
    auto& page = addPage(pages, SettingsPlace::Dsp, tr(L"Output_Dsp"), SettingsOwner::Controlled);
    pages.dspOutputs = ComboBox();
    pages.dspOutputs.SelectionChanged([this](auto&&, auto&&) {
        const int index = pages_->dspOutputs.SelectedIndex();
        if (populating_ || index < 0 || std::cmp_greater_equal(index, pages_->dspChoices.size())) return;
        setDspOutput(pages_->dspChoices[size_t(index)]);
    });
    addGroup(pages, page, {})->row(line(tr(L"Dsp_OutputToSet"), {pages.dspOutputs}));

    pages.chain = addGroup(pages, page, tr(L"Dsp_ChainTitle"));
    const auto indent = [] {
        Border room;
        room.Width(44);
        return room;
    };
    pages.chainGainMode = ComboBox();
    choices(pages.chainGainMode, {L"Settings_ReplayGainOff/Content", L"Settings_ReplayGainTrack/Content",
                                  L"Settings_ReplayGainAlbum/Content", L"Settings_ReplayGainAuto/Content"});
    pages.chainGainMode.SelectionChanged([this](auto&&, auto&&) {
        const int index = pages_->chainGainMode.SelectedIndex();
        if (populating_ || index < 0) return;
        changeDsp([index](SettingsDto& s) { s.replayGain.mode = ReplayGainMode(index); });
    });
    AutomationProperties::SetName(pages.chainGainMode,
                                  tr(L"Settings_ReplayGain/Text") + L", " + tr(L"Settings_ReplayGainMode/Header"));
    auto gain = opening(tr(L"Settings_ReplayGain/Text"), [this] { showSettingsPlace(SettingsPlace::ReplayGain, {}, hstring{}); });
    gain.controls = {pages.chainGainMode};
    gain.lead = indent();
    pages.chainGain = &pages.chain->row(std::move(gain));

    constexpr std::pair<DspNode, SettingsPlace> nodes[] = {{DspNode::Eq, SettingsPlace::Eq},
                                                           {DspNode::Crossfeed, SettingsPlace::Crossfeed},
                                                           {DspNode::Convolution, SettingsPlace::Convolution}};
    for (size_t i = 0; i < std::size(nodes); ++i) {
        const auto [node, place] = nodes[i];
        auto& step = pages.steps[i];
        step.node = node;
        step.use = ToggleSwitch();
        step.use.Toggled([this, node](IInspectable const& sender, auto&&) {
            if (populating_) return;
            const bool on = sender.as<ToggleSwitch>().IsOn();
            changeDsp([node, on](SettingsDto& s) {
                (node == DspNode::Eq          ? s.eq.enabled
                 : node == DspNode::Crossfeed ? s.crossfeed.enabled
                                              : s.convolution.enabled) = on;
            });
        });
        const auto name = tr(dspNodeKey(node));
        step.grip = ui::iconButton(L"\xE784", ui::format(L"Dsp_Move", {std::wstring(name)}),
                                   ui::format(L"Dsp_Move", {std::wstring(name)}));
        step.grip.Style(pages.styles.opener);
        step.grip.Width(36);
        step.grip.Margin(ThicknessHelper::FromLengths(8, 0, 0, 0));
        step.up = menuItem(tr(L"Dsp_MoveUp"), [this, node] { moveDspNode(node, -1); });
        step.down = menuItem(tr(L"Dsp_MoveDown"), [this, node] { moveDspNode(node, 1); });
        MenuFlyout moves;
        moves.Items().Append(step.up);
        moves.Items().Append(step.down);
        auto parts = opening(name, [this, place] { showSettingsPlace(place, {}, hstring{}); });
        parts.controls = {step.use};
        parts.lead = step.grip;
        step.row = &pages.chain->row(std::move(parts));
        step.row->frame.ContextFlyout(moves);
        step.grip.Click([this, moves](IInspectable const& sender, auto&&) {
            if (!pages_->drag.moved) moves.ShowAt(sender.as<FrameworkElement>());
        });
        step.grip.PreviewKeyDown([this, node](auto&&, Input::KeyRoutedEventArgs const& e) {
            const bool up = e.Key() == Windows::System::VirtualKey::Up;
            if (!up && e.Key() != Windows::System::VirtualKey::Down) return;
            e.Handled(true);
            moveDspNode(node, up ? -1 : 1);
        });
        const auto listen = [&](RoutedEvent const& event,
                                void (MainWindow::*handler)(DspNode, Input::PointerRoutedEventArgs const&)) {
            step.grip.AddHandler(
                event,
                box_value(Input::PointerEventHandler(
                    [this, node, handler](auto&&, Input::PointerRoutedEventArgs const& e) { (this->*handler)(node, e); })),
                true);
        };
        listen(UIElement::PointerPressedEvent(), &MainWindow::pressStep);
        listen(UIElement::PointerMovedEvent(), &MainWindow::dragStep);
        listen(UIElement::PointerReleasedEvent(), &MainWindow::dropStep);
        listen(UIElement::PointerCanceledEvent(), &MainWindow::cancelStep);
    }

    const std::wstring monoNote(tr(L"Settings_MonoNote/Text"));
    const std::wstring stop = monoNote.find(L'。') == std::wstring::npos ? L". " : L"。";
    auto mono = folded(tr(dspNodeKey(DspNode::Mono)), {MonoSwitch()},
                       hstring(std::wstring(tr(L"Settings_Mono/OnContent")) + stop + monoNote));
    mono.lead = indent();
    pages.chainMono = &pages.chain->row(std::move(mono));
    pages.chain->afterNote(tr(L"Settings_DspOrderNote/Text"));
    DspRestoreOrderButton().Margin(ThicknessHelper::FromLengths(0, 10, 0, 0));
    pages.chain->after(DspRestoreOrderButton());

    pages.dspNow = &addGroup(pages, page, {})->row(line(tr(L"Dsp_Now"), {}, L" "));

    const auto button = textButton(tr(L"Reset_Button/Content"), [this] {
        const auto output = dspOutput();
        askReset(ui::format(L"Reset_DspQuestion", {std::wstring(labelOf(output))}), tr(L"Reset_DspText"), [this, output] {
            changeDspOf(output, [](SettingsDto& s) {
                auto native = nativeSettings(s);
                setOutputDsp(native, {});
                s = settingsDto(native);
            });
        });
    });
    AutomationProperties::SetName(button, tr(L"Reset_Dsp"));
    addGroup(pages, page, {})->row(line(tr(L"Reset_Dsp"), {button}, tr(L"Reset_DspNote")));
}

void MainWindow::addDspNodePages() {
    auto& pages = *pages_;
    auto& gain = addPage(pages, SettingsPlace::ReplayGain, tr(L"Settings_ReplayGain/Text"), SettingsOwner::Controlled, {},
                         SettingsPlace::Dsp);
    const auto values = addGroup(pages, gain, {});
    values->row(folded(tr(L"Settings_ReplayGainMode/Header"), {ReplayGainModeCombo()}, tr(L"Settings_ReplayGainNote/Text")));
    values->row(line(tr(L"Settings_ReplayGainPreamp/Header"), {ReplayGainPreampBox()}));
    values->row(line(tr(L"Settings_ReplayGainNoValue/Header"), {ReplayGainNoValueBox()}));
    values->row(line(tr(L"Settings_ReplayGainClip/Header"), {ReplayGainClipSwitch()}, tr(L"Settings_ReplayGainClip/OnContent")));
    pages.loudness = &values->row(line(tr(L"Settings_LoudnessAnalysis"), {}, L" "));

    auto& eq = addPage(pages, SettingsPlace::Eq, tr(dspNodeKey(DspNode::Eq)), SettingsOwner::Controlled, {}, SettingsPlace::Dsp);
    const auto bands = addGroup(pages, eq, {});
    bands->row(line(tr(L"Settings_Eq/OnContent"), {EqSwitch()}));
    MenuFlyout more;
    const auto action = [&](const wchar_t* key, auto handler) {
        MenuFlyoutItem item;
        item.Text(tr(key));
        item.Click({this, handler});
        more.Items().Append(item);
        return item;
    };
    action(L"Settings_EqImport/Content", &MainWindow::OnEqImportClick);
    action(L"Settings_EqExport/Content", &MainWindow::OnEqExportClick);
    pages.deletePreset = action(L"Settings_EqDeletePreset/Content", &MainWindow::OnEqDeletePresetClick);
    action(L"Settings_EqReset/Content", &MainWindow::OnEqResetClick);
    const auto moreButton = ui::iconButton(
        L"\xE712",
        ui::format(L"Output_ButtonOn", {std::wstring(tr(L"Output_More")), std::wstring(tr(L"Settings_EqPreset/Header"))}),
        tr(L"Output_More"));
    moreButton.Flyout(more);
    EqPresetCombo().PlaceholderText(tr(L"Settings_EqPreset/PlaceholderText"));
    auto preset = line(tr(L"Settings_EqPreset/Header"), {EqPresetCombo(), EqSavePresetButton(), moreButton});
    for (const auto& item : more.Items()) preset.words = preset.words + L" " + item.as<MenuFlyoutItem>().Text();
    bands->row(std::move(preset));
    bands->body(EqPanel());
    bands->afterNote(tr(L"Settings_EqNote/Text"));

    auto& crossfeed = addPage(pages, SettingsPlace::Crossfeed, tr(dspNodeKey(DspNode::Crossfeed)), SettingsOwner::Controlled, {},
                              SettingsPlace::Dsp);
    const auto mixing = addGroup(pages, crossfeed, {});
    mixing->row(line(tr(L"Settings_CrossfeedUse"), {CrossfeedSwitch()}, tr(L"Settings_Crossfeed/OnContent")));
    mixing->row(line(tr(L"Settings_CrossfeedPreset/Header"), {CrossfeedPresetCombo()}));
    mixing->row(line(tr(L"Settings_CrossfeedCutoff/Header"), {CrossfeedCutoffBox()}));
    mixing->row(line(tr(L"Settings_CrossfeedFeed/Header"), {CrossfeedFeedBox()}, tr(L"Settings_CrossfeedFeedNote")));
    mixing->afterNote(tr(L"Settings_CrossfeedNote/Text"));

    auto& convolution = addPage(pages, SettingsPlace::Convolution, tr(dspNodeKey(DspNode::Convolution)),
                                SettingsOwner::Controlled, {}, SettingsPlace::Dsp);
    const auto impulse = addGroup(pages, convolution, {});
    impulse->row(line(tr(L"Settings_Convolution/OnContent"), {ConvolutionSwitch()}));
    impulse->row(detailed(line(tr(L"Settings_ConvolutionFile"), {ConvolutionChooseButton(), ConvolutionRemoveButton()}),
                          {ConvolutionFileText(), ConvolutionInfoText()}));
    impulse->afterNote(tr(L"Settings_ConvolutionNote/Text"));
}

void MainWindow::addInterfacePage() {
    auto& pages = *pages_;
    auto& page = addPage(pages, SettingsPlace::Interface, tr(L"Settings_Interface/Text"), SettingsOwner::ThisComputer);
    const auto appearance = addGroup(pages, page, tr(L"Settings_Appearance"));
    appearance->row(line(tr(L"Settings_Language/Header"), {LanguageCombo()}));
    appearance->row(line(tr(L"Settings_Theme/Header"), {ThemeCombo()}));
    pages.accent = &appearance->row(
        line(tr(L"Settings_AccentHeader/Text"), {AccentSwatches(), AccentWindowsButton(), AccentCustomButton()}, L" "));

    const auto window = addGroup(pages, page, tr(L"Settings_Window"));
    window->row(line(tr(L"Settings_CloseAction/Header"), {CloseActionCombo()}));
    window->row(detailed(
        line(tr(L"Settings_StartWithWindows/Header"), {StartWithWindowsSwitch()}, tr(L"Settings_StartWithWindows/OnContent")),
        {StartWithWindowsNote(), StartWithWindowsError()}));
    window->row(line(tr(L"Settings_FolderTree/OnContent"), {FolderTreeSwitch()}));

    const auto more = addGroup(pages, page, {});
    more->row(opening(
        tr(L"Settings_Hotkeys/Text"), [this] { showSettingsPlace(SettingsPlace::Hotkeys, {}, hstring{}); },
        tr(L"Settings_HotkeysNote")));
    GuideButton().Content(box_value(tr(L"Settings_Open")));
    AutomationProperties::SetName(GuideButton(), tr(L"Settings_Open") + L", " + tr(L"Settings_Guide/Content"));
    more->row(line(tr(L"Settings_Guide/Content"), {GuideButton()}));
    addReset(
        page,
        [this] {
            camel::startup::disable();
            queueOpen_ = false;
            updateQueuePanel();
            resetSettings(camel::SettingsPage::Interface);
            changeLanguage();
        },
        L"Reset_InterfacePageText");

    auto& keys = addPage(pages, SettingsPlace::Hotkeys, tr(L"Settings_Hotkeys/Text"), SettingsOwner::ThisComputer, {},
                         SettingsPlace::Interface);
    pages.hotkeys = addGroup(pages, keys, tr(L"Settings_SystemWide"));
    pages.hotkeys->afterNote(tr(L"Settings_HotkeysText/Text"));
    HotkeyDefaultsButton().Margin(ThicknessHelper::FromLengths(0, 10, 0, 0));
    pages.hotkeys->after(HotkeyDefaultsButton());
    const auto inWindow = addGroup(pages, keys, tr(L"Settings_WindowKeys/Text"));
    const std::wstring all(tr(L"Settings_WindowKeysText/Text"));
    for (size_t at = 0; at < all.size();) {
        const size_t end = std::min(all.find(L" · ", at), all.size());
        std::wstring item = all.substr(at, end - at), rest;
        const size_t stop = std::min(item.find(L'。'), item.find(L". "));
        if (stop != std::wstring::npos) {
            rest = item.substr(stop + 1);
            rest.erase(0, rest.find_first_not_of(L' '));
            item.resize(stop);
        }
        inWindow->row(line(hstring(item), {}, hstring(rest)));
        at = end + 3;
    }
}

void MainWindow::addConnectionsPage() {
    auto& pages = *pages_;
    auto& page = addPage(pages, SettingsPlace::Connections, tr(L"Settings_Connections"), SettingsOwner::None);
    const auto role = addGroup(pages, page, tr(L"Settings_Role"), SettingsOwner::ThisComputer);
    pages.role = &role->row(line({}, {ControlAnotherButton(), PlayHereButton(), UpdateServerButton()}));
    AutomationProperties::SetName(OwnNameBox(), tr(L"Settings_OwnName/Header"));
    AutomationProperties::SetName(DeviceNameBox(), tr(L"Settings_DeviceName/Header"));
    pages.ownName =
        &role->row(line(tr(L"Settings_OwnName/Header"), {OwnNameBox(), OwnNameButton()}, tr(L"Settings_OwnNameText/Text")));
    pages.deviceName =
        &role->row(detailed(line(tr(L"Settings_DeviceName/Header"), {DeviceNameBox(), RenameDeviceButton()}), {RenameText()}));
    pages.deviceName->reveal(false);

    const auto others = addGroup(pages, page, tr(L"Settings_ControlByOthers"), SettingsOwner::Controlled);
    pages.allowControl = &others->row(detailed(line(tr(L"Control_Allow"), {AllowControlSwitch()}), {AllowControlText()}));
    pages.codeRequired =
        &others->row(line(tr(L"Settings_CodeRequired"), {CodeRequiredSwitch()}, tr(L"Settings_CodeRequiredNote")));
    pages.codeRequired->reveal(false);
    others->body(PairedDeviceRows());
    pages.paired = &others->row(
        line(tr(L"Settings_PairedDevices/Text"), {ShowPairingCodeButton(), ResetOwnerButton()}, tr(L"Settings_PairedNote")));
    pages.paired->reveal(false);
    others->after(ControlFirewallNotice());
    others->after(PublicNetworkNotice());

    const auto online = addGroup(pages, page, tr(L"Settings_OnlineServices"), SettingsOwner::ThisComputer);
    online->row(detailed(line(tr(L"Settings_Discord/OnContent"), {DiscordSwitch()}), {DiscordStatusText()}));
    online->row(folded(tr(L"Settings_DiscordCovers/OnContent"), {DiscordCoversSwitch()}, tr(L"Settings_DiscordCoversNote/Text")));
    const auto played = addGroup(pages, page, {}, SettingsOwner::Controlled);
    pages.listenBrainz = &played->row(
        folded(tr(L"Settings_ListenBrainz/OnContent"), {ListenBrainzSwitch()}, tr(L"Settings_ListenBrainzNote/Text")));
    AutomationProperties::SetName(ListenBrainzTokenBox(), tr(L"ListenBrainz_Token"));
    ConnectListenBrainzButton().Content(box_value(tr(L"ListenBrainz_Connect")));
    DisconnectListenBrainzButton().Content(box_value(tr(L"ListenBrainz_Disconnect")));
    pages.listenBrainzToken = &played->row(detailed(
        line(tr(L"ListenBrainz_Token"), {ListenBrainzTokenBox(), ConnectListenBrainzButton()}, tr(L"ListenBrainz_TokenNote")),
        {ListenBrainzProblemText()}));
    pages.listenBrainzUser = &played->row(line({}, {DisconnectListenBrainzButton()}));
    showListenBrainz();
    played->row(line(tr(L"Settings_ArtistPictures/OnContent"), {ArtistPicturesSwitch()}));
    addReset(page, [this] { resetSettings(camel::SettingsPage::Connections); }, L"Reset_ConnectionsPageText");
}

void MainWindow::addAboutPage() {
    auto& pages = *pages_;
    auto& page = addPage(pages, SettingsPlace::About, tr(L"Settings_AboutMaintenance"), SettingsOwner::None);
    addGroup(pages, page, {}, SettingsOwner::ThisComputer)
        ->row(line(L"CamelPlayer " CAMEL_VERSION_STRING, {AboutGitHubLink()},
                   tr(L"Settings_AboutLicense/Text") + L" · " + tr(L"Settings_AboutAirPlay/Text")));

    const auto updates = addGroup(pages, page, tr(L"Settings_AutoUpdate/Header"), SettingsOwner::ThisComputer);
    updates->row(line(tr(L"Settings_AutoUpdate/OnContent"), {AutoUpdateSwitch()}));
    updates->row(detailed(line(tr(L"Settings_CheckUpdates/Content"), {CheckUpdatesButton()}), {UpdateStatusText()}));
    updates->row(detailed(line(tr(L"Settings_CheckInstall/Content"), {CheckInstallButton()}, tr(L"Settings_CheckInstallNote")),
                          {InstallStatusText()}));

    const auto diagnostics = addGroup(pages, page, tr(L"Settings_Diagnostics/Text"));
    diagnostics->row(
        folded(tr(L"Settings_DiagnosticButton/Content"), {DiagnosticButton()}, tr(L"Settings_DiagnosticsText/Text")));
    diagnostics->row(line(tr(L"Settings_DiagnosticPaths/Content"), {DiagnosticPathsSwitch()}));

    const auto data = addGroup(pages, page, tr(L"Reset_DataHeader/Text"), SettingsOwner::ThisComputer);
    auto location = line(hstring(camel::dataDirectory().wstring()), {OpenDataFolderButton(), MoveDataButton()}, L" ");
    location.words = tr(L"Reset_DataHeader/Text");
    pages.data = &data->row(std::move(location));

    Button all;
    all.Content(box_value(tr(L"Reset_AllButton/Content") + L"…"));
    all.Tag(box_value(hstring(L"all")));
    all.Click({this, &MainWindow::OnResetClick});
    addGroup(pages, page, {}, SettingsOwner::ThisComputer)
        ->row(line(tr(L"Reset_AllTitle/Text"), {all}, tr(L"Reset_AllText/Text")));
}

void MainWindow::openSettings(SettingsPlace place, const std::optional<ui::OutputKey>& output) {
    openNowPlaying(ui::NowPlayingState::Closed);
    if (SettingsPanel().Visibility() != Visibility::Visible) returnToPage(L"settings");
    showSettingsPlace(place, output, hstring{});
}

void MainWindow::showSettingsPlace(SettingsPlace place, const std::optional<ui::OutputKey>& output,
                                   const std::optional<hstring>& focus) {
    auto& pages = *pages_;
    const bool same = pages.place == place && pages.output == output;
    pages.place = place;
    pages.output = output;
    pages.listShown = false;
    if (!SettingsSearchBox().Text().empty()) SettingsSearchBox().Text({});
    pages.hits.clear();
    if (place == SettingsPlace::Output) {
        fillOutputPage();
        if (pages.place != place) return;
    } else if (categoryOf(place) == SettingsPlace::Dsp) {
        showDsp();
        showLoudnessProgress();
    }
    SettingsBody().Children().Clear();
    SettingsBody().Children().Append(pages.pages[place].body);
    ui::show(SettingsBody(), true);
    ui::show(SettingsFound(), false);
    layOutSettings();
    showSettingsHeader();
    if (!same) SettingsScroller().ChangeView(nullptr, 0.0, nullptr, true);
    if (!focus) return;
    DispatcherQueue().TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak(), key = *focus] {
        const auto self = weak.get();
        if (!self) return;
        if (key.empty()) {
            if (self->SettingsCrumb().Visibility() == Visibility::Visible) self->SettingsCrumb().Focus(FocusState::Programmatic);
            return;
        }
        for (const auto& group : self->pages_->pages[self->pages_->place].groups)
            for (const auto& row : group->rows())
                if (row->key == key && row->shown()) return onceLoaded(row->frame, [line = row.get()] { line->focus(); });
    });
}

void MainWindow::showSettingsHeader() {
    auto& pages = *pages_;
    const auto& page = pages.pages[pages.place];
    const bool searching = !SettingsSearchBox().Text().empty();
    hstring title = page.title, note = page.note;
    if (pages.place == SettingsPlace::Output && pages.output) {
        title = labelOf(*pages.output);
        const auto backend = pages.output->backend;
        const auto kind = isNetworkPlayer(backend) ? tr(L"Output_NetworkGroup") : ui::utf8(backendName(backend));
        note = kind + L" · " + tr(L"Settings_ApplyNote/Text");
    } else if (page.up == SettingsPlace::Dsp) {
        note = ui::format(L"Dsp_MenuForOutput", {std::wstring(labelOf(dspOutput()))});
    }
    if (searching) {
        title = ui::format(L"Settings_SearchFor", {std::wstring(SettingsSearchBox().Text())});
        note = pages.hits.empty() ? tr(L"Settings_SearchNone") : hstring{};
    }
    SettingsPageTitle().Text(title);
    ui::show(SettingsPageNote(), !note.empty());
    if (searching)
        setAnnounced(SettingsPageNote(), note);
    else
        SettingsPageNote().Text(note);
    const auto up = page.up ? pages.pages[*page.up].title : tr(L"Settings_Title/Text");
    SettingsCrumb().Content(box_value(L"‹ " + up));
    ui::show(SettingsCrumb(), !searching && (page.up || pages.narrow));
    const auto owner = searching ? hstring{} : settingsOwner(page.owner);
    SettingsPageOwner().Text(owner);
    ui::show(SettingsPageBadge(), !owner.empty());
    pages.choosing = true;
    const auto category = size_t(categoryOf(pages.place));
    SettingsList().SelectedIndex(searching ? -1 : int32_t(category));
    pages.choosing = false;
    for (size_t i = 0; i < pages.categories.size(); ++i)
        pages.categories[i].FontWeight(!searching && i == category ? Microsoft::UI::Text::FontWeights::SemiBold()
                                                                   : Microsoft::UI::Text::FontWeights::Normal());
}

hstring MainWindow::settingsOwner(SettingsOwner owner) const {
    if (owner == SettingsOwner::None || !std::dynamic_pointer_cast<RemoteServer>(server_)) return {};
    return owner == SettingsOwner::ThisComputer ? tr(L"Settings_ThisComputer") : hstring(toWide(settings_.controlled.name));
}

void MainWindow::showSettingsOwners() {
    for (const auto& [place, page] : pages_->pages)
        for (const auto& group : page.groups) group->own(settingsOwner(group->owner));
    showSettingsHeader();
}

void MainWindow::layOutSettings() {
    auto& pages = *pages_;
    const double width = SettingsPanel().ActualWidth();
    pages.narrow = width > 0 && width < kNarrowest;
    const bool searching = !SettingsSearchBox().Text().empty();
    const bool list = !pages.narrow || pages.listShown || searching;
    const auto side = SettingsSide();
    const auto page = SettingsScroller();
    ui::show(side, list);
    ui::show(SettingsList(), !pages.narrow || !searching);
    ui::show(page, !pages.narrow || searching || !pages.listShown);
    const int span = pages.narrow ? 1 : 2;
    Grid::SetRowSpan(side, span);
    Grid::SetColumnSpan(side, pages.narrow ? 2 : 1);
    Grid::SetRow(page, pages.narrow ? 1 : 0);
    Grid::SetRowSpan(page, span);
    Grid::SetColumn(page, pages.narrow ? 0 : 1);
    Grid::SetColumnSpan(page, pages.narrow ? 2 : 1);
}

void MainWindow::OnSettingsSizeChanged(IInspectable const&, SizeChangedEventArgs const& e) {
    if (!pages_ || e.PreviousSize().Width == e.NewSize().Width) return;
    const bool narrow = pages_->narrow;
    layOutSettings();
    if (narrow != pages_->narrow) showSettingsHeader();
}

void MainWindow::OnSettingsPlaceSelected(IInspectable const&, SelectionChangedEventArgs const&) {
    const int index = SettingsList().SelectedIndex();
    if (!pages_ || pages_->choosing || pages_->narrow || index < 0) return;
    showSettingsPlace(SettingsPlace(index));
}

void MainWindow::OnSettingsPlaceClick(IInspectable const&, ItemClickEventArgs const& e) {
    uint32_t index = 0;
    if (!SettingsList().Items().IndexOf(e.ClickedItem(), index)) return;
    showSettingsPlace(SettingsPlace(index));
}

void MainWindow::OnSettingsCrumbClick(IInspectable const&, RoutedEventArgs const&) {
    auto& pages = *pages_;
    const auto& page = pages.pages[pages.place];
    if (page.up) {
        const hstring from =
            pages.output ? ui::utf8(zoneId(pages.output->backend, pages.output->id)) : pages.pages[pages.place].title;
        showSettingsPlace(*page.up, {}, from);
        return;
    }
    pages.listShown = true;
    layOutSettings();
    if (const auto item = SettingsList().ContainerFromIndex(SettingsList().SelectedIndex()).try_as<Control>())
        item.Focus(FocusState::Programmatic);
}

bool MainWindow::settingsBack() {
    if (!pages_ || SettingsPanel().Visibility() != Visibility::Visible || !SettingsSearchBox().Text().empty()) return false;
    auto& pages = *pages_;
    if (pages.narrow ? pages.listShown : !pages.pages[pages.place].up) return false;
    OnSettingsCrumbClick({}, {});
    return true;
}

void MainWindow::OnSettingsSearchChanged(IInspectable const&, TextChangedEventArgs const&) {
    if (!pages_) return;
    if (SettingsSearchBox().Text().empty()) {
        if (SettingsFound().Visibility() == Visibility::Collapsed && SettingsBody().Visibility() == Visibility::Visible) return;
        pages_->hits.clear();
        ui::show(SettingsFound(), false);
        ui::show(SettingsBody(), true);
        layOutSettings();
        showSettingsHeader();
        return;
    }
    findSettings();
    SettingsResults().Items().Clear();
    for (const auto& hit : pages_->hits) {
        TextBlock title;
        title.Style(pages_->styles.title);
        title.Text(hit.title);
        TextBlock trail;
        trail.Style(pages_->styles.note);
        trail.Text(hit.trail);
        StackPanel item;
        item.Margin(ThicknessHelper::FromLengths(0, 8, 0, 8));
        item.Children().Append(title);
        item.Children().Append(trail);
        AutomationProperties::SetName(item, hit.title + L", " + hit.trail);
        SettingsResults().Items().Append(item);
    }
    ui::show(SettingsBody(), false);
    ui::show(SettingsFound(), !pages_->hits.empty());
    layOutSettings();
    showSettingsHeader();
}

void MainWindow::findSettings() {
    auto& pages = *pages_;
    pages.hits.clear();
    std::wstring wanted(SettingsSearchBox().Text());
    wanted.erase(0, wanted.find_first_not_of(L" \t　"));
    wanted.erase(wanted.find_last_not_of(L" \t　") + 1);
    wanted = ui::lowered(std::move(wanted));
    if (wanted.empty()) return;
    std::array<std::vector<ui::SettingsHit>, 3> ranked;
    const auto look = [&](SettingsPlace place, const std::optional<ui::OutputKey>& output, hstring const& trail,
                          const ui::SettingGroup& group, const ui::SettingRow& row) {
        if ((row.searched() + L' ' + ui::lowered(std::wstring(group.title()))).find(wanted) == std::wstring::npos) return false;
        const size_t at = ui::lowered(std::wstring(row.title.Text())).find(wanted);
        ranked[at == 0 ? 0 : at != std::wstring::npos ? 1 : 2].push_back({place, output, row.title.Text(), trail, row.key});
        return true;
    };
    const auto lookThrough = [&](SettingsPlace place) {
        const auto& page = pages.pages[place];
        const hstring trail = page.up ? pages.pages[*page.up].title + L" › " + page.title : page.title;
        for (const auto& group : page.groups)
            if (group->allowed())
                for (const auto& row : group->rows())
                    if (row->shown()) look(place, {}, trail, *group, *row);
    };
    for (size_t i = 0; i < ui::kSettingsCategories; ++i) lookThrough(SettingsPlace(i));
    for (const auto place : {SettingsPlace::ReplayGain, SettingsPlace::Eq, SettingsPlace::Crossfeed, SettingsPlace::Convolution,
                             SettingsPlace::Hotkeys})
        lookThrough(place);
    const auto real = nativeSettings(settings_);
    const auto devices = server_->snapshot().devices;
    auto rows = camel::server::outputRows(real, devices);
    std::ranges::stable_partition(rows, &OutputRow::selected);
    std::set<std::wstring> found;
    for (const auto& output : rows) {
        const auto shown = settingsDto(camel::server::withOutputParameters(real, output.backend, output.id, devices));
        const ui::OutputKey key{output.backend, output.id};
        const hstring trail = pages.pages[SettingsPlace::Outputs].title + L" › " + outputRowLabel(output);
        const auto lookIn = [&](const ui::SettingGroup& group) {
            for (const auto& row : group.rows()) {
                if (output.pair && row.get() == pages.airplayChannels) continue;
                if (row->shownWith && !row->shownWith(shown)) continue;
                if (&group == pages.status.get() && !row->shown()) continue;
                const std::wstring title(row->title.Text());
                if (!found.contains(title) && look(SettingsPlace::Output, key, trail, group, *row)) found.insert(title);
            }
        };
        if (output.selected) lookIn(*pages.status);
        for (const auto& [group, applies] : pages.outputGroups)
            if (applies(output.backend)) lookIn(*group);
    }
    for (auto& rank : ranked)
        for (auto& hit : rank)
            if (pages.hits.size() < kMostHits) pages.hits.push_back(std::move(hit));
}

void MainWindow::OnSettingsSearchKeyDown(IInspectable const&, Input::KeyRoutedEventArgs const& e) {
    using Windows::System::VirtualKey;
    if (e.Key() == VirtualKey::Escape && !SettingsSearchBox().Text().empty()) {
        SettingsSearchBox().Text({});
        e.Handled(true);
    } else if ((e.Key() == VirtualKey::Enter || e.Key() == VirtualKey::Down) && !pages_->hits.empty()) {
        if (const auto first = SettingsResults().ContainerFromIndex(0).try_as<Control>()) first.Focus(FocusState::Keyboard);
        e.Handled(true);
    }
}

void MainWindow::OnSettingsResultClick(IInspectable const&, ItemClickEventArgs const& e) {
    uint32_t index = 0;
    if (!SettingsResults().Items().IndexOf(e.ClickedItem(), index) || index >= pages_->hits.size()) return;
    const auto hit = pages_->hits[index];
    showSettingsPlace(hit.place, hit.output);
    DispatcherQueue().TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak(), key = hit.key] {
        if (const auto self = weak.get()) self->lightSetting(key);
    });
}

void MainWindow::lightSetting(hstring const& key) {
    auto& pages = *pages_;
    for (const auto& group : pages.pages[pages.place].groups) {
        if (!group->allowed()) continue;
        for (const auto& row : group->rows()) {
            if (row->key != key || !row->shown()) continue;
            group->unfold();
            if (const auto frame = pages.lit.get()) frame.ClearValue(Border::BackgroundProperty());
            pages.lit = make_weak(row->frame);
            row->light(true);
            pages.lightTimer.Start();
            onceLoaded(row->frame, [weak = get_weak(), place = pages.place, line = row.get()] {
                const auto self = weak.get();
                if (!self || self->pages_->place != place) return;
                line->frame.UpdateLayout();
                BringIntoViewOptions options;
                options.VerticalAlignmentRatio(0.5);
                options.AnimationDesired(false);
                line->frame.StartBringIntoView(options);
                line->focus();
            });
            return;
        }
    }
}

} // namespace winrt::CamelPlayer::implementation
