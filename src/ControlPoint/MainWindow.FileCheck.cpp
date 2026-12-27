// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "pch.h"

#include "MainWindow.xaml.h"

#include <algorithm>
#include <chrono>
#include <filesystem>

#include "ShowInFolder.h"
#include "UiText.h"
#include "Common/util/Log.h"
#include "Common/platform/win/WideText.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace camel::server;
using ui::tr;

namespace winrt::CamelPlayer::implementation {

namespace {

std::wstring dayOf(int64_t seconds) {
    const auto local = std::chrono::current_zone()->to_local(std::chrono::sys_seconds(std::chrono::seconds(seconds)));
    const std::chrono::year_month_day day(std::chrono::floor<std::chrono::days>(local));
    wchar_t text[16];
    swprintf_s(text, L"%04d-%02u-%02u", int(day.year()), unsigned(day.month()), unsigned(day.day()));
    return text;
}

const wchar_t* problemKey(FileProblemKind kind) {
    switch (kind) {
    case FileProblemKind::Unreadable:
        return L"FileCheck_Unreadable";
    case FileProblemKind::CutShort:
        return L"FileCheck_CutShort";
    case FileProblemKind::ChecksumMismatch:
        return L"FileCheck_ChecksumMismatch";
    case FileProblemKind::None:
    case FileProblemKind::Damaged:
        break;
    }
    return L"FileCheck_Damaged";
}

} // namespace

winrt::fire_and_forget MainWindow::refreshFileCheck() {
    auto weak = get_weak();
    auto server = server_;
    if (!server || fileCheckReading_) co_return;
    if (!server->serves("fileCheck")) {
        pages_->fileCheck->allow(false);
        co_return;
    }
    fileCheckReading_ = true;
    winrt::apartment_context foreground;
    co_await winrt::resume_background();
    std::optional<FileCheckProgress> progress;
    std::vector<FileProblem> problems;
    bool listed = false;
    try {
        progress = server->fileCheckProgress();
        if (auto self = weak.get(); self && (!self->shownFileCheck_ || self->shownFileCheck_->problems != progress->problems ||
                                             self->shownFileCheck_->completed != progress->completed ||
                                             self->shownFileCheck_->running != progress->running)) {
            problems = server->fileProblems();
            listed = true;
        }
    } catch (const std::exception& e) {
        camel::log::warn("file check: %s", e.what());
    }
    co_await foreground;
    auto self = weak.get();
    if (!self) co_return;
    self->fileCheckReading_ = false;
    if (!progress) co_return;
    self->showFileCheck(*progress, listed ? std::optional(std::move(problems)) : std::nullopt);
}

void MainWindow::showFileCheck(const FileCheckProgress& progress, std::optional<std::vector<FileProblem>> problems) {
    pages_->fileCheck->allow(true);
    shownFileCheck_ = progress;
    FileCheckButton().Content(box_value(tr(progress.running ? L"FileCheck_Stop" : L"FileCheck_Now")));
    hstring text;
    if (progress.running)
        text = ui::format(L"FileCheck_Running", {ui::count(progress.checked), ui::count(progress.total)});
    else if (!progress.completed)
        text = tr(L"FileCheck_Never");
    else if (!progress.problems)
        text = ui::format(L"FileCheck_AllSound", {dayOf(progress.completed)});
    else
        text = ui::format(L"FileCheck_Found",
                          {dayOf(progress.completed), std::wstring(ui::counted(L"FileCheck_Files", progress.problems))});
    if (FileCheckText().Text() != text) FileCheckText().Text(text);
    FileCheckBar().Visibility(progress.running ? Visibility::Visible : Visibility::Collapsed);
    FileCheckBar().IsIndeterminate(progress.total <= 0);
    FileCheckBar().Maximum(double(std::max<int64_t>(progress.total, 1)));
    FileCheckBar().Value(double(progress.checked));
    showingFileCheck_ = true;
    FileCheckMonthlySwitch().IsOn(progress.monthly);
    showingFileCheck_ = false;
    if (!problems) return;
    FileProblemList().Items().Clear();
    const bool here = server_ && server_->filesHere();
    for (const auto& problem : *problems) {
        Grid row;
        row.Style(SettingsPanel().Resources().Lookup(box_value(L"ListedRowStyle")).as<Microsoft::UI::Xaml::Style>());
        row.ColumnDefinitions().Append(ColumnDefinition());
        ColumnDefinition button;
        button.Width(GridLengthHelper::Auto());
        row.ColumnDefinitions().Append(button);
        StackPanel lines;
        lines.VerticalAlignment(VerticalAlignment::Center);
        TextBlock path;
        path.Text(camel::toWide(problem.path));
        path.TextTrimming(TextTrimming::CharacterEllipsis);
        ToolTipService::SetToolTip(path, box_value(hstring(camel::toWide(problem.path))));
        lines.Children().Append(path);
        TextBlock what;
        what.Text(tr(problemKey(problem.kind)));
        what.Style(SettingsPanel().Resources().Lookup(box_value(L"SettingNoteStyle")).as<Microsoft::UI::Xaml::Style>());
        if (const auto at = camel::server::firstDamageAt(problem.detail))
            ToolTipService::SetToolTip(what, box_value(ui::format(L"FileCheck_DamagedAt", {ui::formatTime(double(*at))})));
        lines.Children().Append(what);
        row.Children().Append(lines);
        Automation::AutomationProperties::SetName(row, hstring(camel::toWide(problem.path)) + L", " + what.Text());
        if (here) {
            Button open;
            open.Content(box_value(tr(L"FileDetails_OpenFolder")));
            open.VerticalAlignment(VerticalAlignment::Center);
            Automation::AutomationProperties::SetName(open, tr(L"FileDetails_OpenFolder") + L", " + path.Text());
            open.Click([file = std::filesystem::path(camel::toWide(problem.path))](auto&&, auto&&) { ui::showInFolder(file); });
            Grid::SetColumn(open, 1);
            row.Children().Append(open);
        }
        FileProblemList().Items().Append(row);
    }
    FileProblemList().Visibility(problems->empty() ? Visibility::Collapsed : Visibility::Visible);
}

winrt::fire_and_forget MainWindow::OnFileCheckClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    auto strong = get_strong();
    auto server = server_;
    if (!server) co_return;
    const bool start = !(shownFileCheck_ && shownFileCheck_->running);
    winrt::apartment_context foreground;
    co_await winrt::resume_background();
    try {
        server->checkFiles(start);
    } catch (const std::exception& e) {
        camel::log::warn("file check: %s", e.what());
    }
    co_await foreground;
    shownFileCheck_.reset();
    refreshFileCheck();
}

winrt::fire_and_forget MainWindow::OnFileCheckMonthlyToggled(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    auto strong = get_strong();
    auto server = server_;
    if (showingFileCheck_ || !server) co_return;
    const bool on = FileCheckMonthlySwitch().IsOn();
    co_await winrt::resume_background();
    try {
        server->setFileCheckMonthly(on);
    } catch (const std::exception& e) {
        camel::log::warn("file check: %s", e.what());
    }
}

} // namespace winrt::CamelPlayer::implementation
