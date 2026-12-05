// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The sleep timer (OP-R151): from the play button's menu and the tray, for the zone in view, its time left shown beside
// the position.

#include "pch.h"

#include "MainWindow.xaml.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "DialogPlacement.h"
#include "UiText.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace camel::server;
using ui::tr;

namespace winrt::CamelPlayer::implementation {

void MainWindow::setSleep(std::optional<SleepRequest> sleep) {
    Command command;
    command.kind = CommandKind::SetSleepTimer;
    command.sleep = sleep;
    submitCommand(std::move(command));
}

// Minutes asked for, 1 to 600.
winrt::fire_and_forget MainWindow::askSleepMinutes() {
    auto strong = get_strong();
    ContentDialog dialog;
    ui::placeDialog(dialog, Content().XamlRoot());
    dialog.Title(box_value(tr(L"Sleep_OtherTitle")));
    NumberBox minutes;
    minutes.Header(box_value(tr(L"Sleep_MinutesLabel")));
    minutes.Minimum(1);
    minutes.Maximum(600);
    minutes.Value(90);
    minutes.SpinButtonPlacementMode(NumberBoxSpinButtonPlacementMode::Inline);
    dialog.Content(minutes);
    dialog.PrimaryButtonText(tr(L"Sleep_Start"));
    dialog.CloseButtonText(tr(L"Reset_Cancel"));
    dialog.DefaultButton(ContentDialogButton::Primary);
    if (co_await ui::showDialog(dialog) != ContentDialogResult::Primary || std::isnan(minutes.Value())) co_return;
    setSleep(SleepRequest{SleepKind::AtTime, uint32_t(std::clamp(minutes.Value(), 1.0, 600.0))});
}

void MainWindow::OnSleepClick(Windows::Foundation::IInspectable const& sender, RoutedEventArgs const&) {
    const auto tag = unbox_value_or<hstring>(sender.as<FrameworkElement>().Tag(), L"");
    if (tag == L"cancel")
        setSleep(std::nullopt);
    else if (tag == L"track")
        setSleep(SleepRequest{SleepKind::AfterTrack});
    else if (tag == L"album")
        setSleep(SleepRequest{SleepKind::AfterAlbum});
    else if (tag == L"other")
        askSleepMinutes();
    else
        setSleep(SleepRequest{SleepKind::AtTime, uint32_t(std::stoul(std::wstring(tag)))});
}

// The menu's minutes, and the time left of the zone in view, every refresh.
void MainWindow::showSleep(const Snapshot& snapshot) {
    const bool served = server_ && server_->serves("sleepTimer");
    SleepMenu().Visibility(served ? Visibility::Visible : Visibility::Collapsed);
    if (Sleep15Item().Text().empty())
        for (const auto& [item, minutes] : {std::pair{Sleep15Item(), 15}, std::pair{Sleep30Item(), 30},
                                            std::pair{Sleep45Item(), 45}, std::pair{Sleep60Item(), 60}})
            item.Text(ui::format(L"Sleep_Minutes", {std::to_wstring(minutes)}));
    const auto zone = std::ranges::find(snapshot.zones, snapshot.selectedZone, &ZoneSnapshot::id);
    const auto sleep = served && zone != snapshot.zones.end() ? zone->sleep : std::nullopt;
    SleepCancelItem().IsEnabled(sleep.has_value());
    SleepPanel().Visibility(sleep ? Visibility::Visible : Visibility::Collapsed);
    if (!sleep) return;
    std::wstring left;
    std::wstring spoken;
    if (sleep->kind == SleepKind::AfterTrack) {
        left = spoken = tr(L"Sleep_LeftTrack");
    } else if (sleep->kind == SleepKind::AfterAlbum) {
        left = spoken = tr(L"Sleep_LeftAlbum");
    } else {
        const auto now =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        left = ui::formatTime(double(std::max<int64_t>(0, sleep->endsAt - now)) / 1000.0);
        spoken = ui::format(L"Sleep_LeftTime", {left});
    }
    if (SleepText().Text() != left) {
        SleepText().Text(left);
        const auto name = ui::format(L"Sleep_Left", {spoken});
        Automation::AutomationProperties::SetName(SleepText(), name);
        ToolTipService::SetToolTip(SleepPanel(), box_value(name));
    }
}

} // namespace winrt::CamelPlayer::implementation
