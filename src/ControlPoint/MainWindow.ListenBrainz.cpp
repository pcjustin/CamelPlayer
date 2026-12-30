// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "pch.h"

#include "MainWindow.xaml.h"
#include "MainWindowParts.h"

#include <optional>
#include <string>
#include <utility>

#include "SettingsPages.h"
#include "UiText.h"
#include "Common/platform/win/WideText.h"
#include "Common/util/Log.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace camel::server;
using ui::tr;

namespace winrt::CamelPlayer::implementation {

using namespace mainwindow;

void MainWindow::showListenBrainz() {
    const bool served = server_ && server_->serves("listenBrainz");
    const bool known = served && settings_.listenBrainz && listenBrainz_;
    const bool connected = known && !listenBrainz_->user.empty();
    pages_->listenBrainz->reveal(served);
    pages_->listenBrainzToken->reveal(known && !connected);
    pages_->listenBrainzUser->reveal(connected);
    if (!connected) return;
    pages_->listenBrainzUser->setTitle(ui::format(L"ListenBrainz_Connected", {camel::toWide(listenBrainz_->user)}));
    std::wstring said;
    const auto say = [&said](hstring const& text) {
        if (!said.empty()) said += L' ';
        said += text;
    };
    if (listenBrainz_->problem == ListenBrainzProblem::TokenRefused) say(tr(L"ListenBrainz_TokenRefused"));
    if (listenBrainz_->problem == ListenBrainzProblem::Unreachable) say(tr(L"ListenBrainz_Unreachable"));
    if (listenBrainz_->waiting > 0) say(ui::format(L"ListenBrainz_Waiting", {std::to_wstring(listenBrainz_->waiting)}));
    pages_->listenBrainzUser->setNote(hstring(said));
}

void MainWindow::allowListenBrainz() {
    ConnectListenBrainzButton().IsEnabled(!listenBrainzAsking_ && !trimmed(ListenBrainzTokenBox().Password()).empty());
}

winrt::fire_and_forget MainWindow::connectListenBrainz(std::string token) {
    auto strong = get_strong();
    const auto server = server_;
    if (!server || listenBrainzAsking_) co_return;
    listenBrainzAsking_ = true;
    ++listenBrainzAsked_;
    ListenBrainzProblemText().Text({});
    allowListenBrainz();
    winrt::apartment_context foreground;
    co_await winrt::resume_background();
    std::optional<ListenBrainzStatus> told;
    try {
        told = server->connectListenBrainz(token);
    } catch (const std::exception& e) {
        camel::log::warn("ListenBrainz: %s", e.what());
    }
    co_await foreground;
    listenBrainzAsking_ = false;
    ++listenBrainzAsked_;
    allowListenBrainz();
    if (server != server_) co_return;
    const auto root = Content().XamlRoot();
    const auto focused = root ? Input::FocusManager::GetFocusedElement(root) : nullptr;
    const bool here = focused && (focused == ListenBrainzTokenBox() || focused == DisconnectListenBrainzButton());
    if (told) listenBrainz_ = told;
    const bool connected = listenBrainz_ && !listenBrainz_->user.empty();
    if (connected) ListenBrainzTokenBox().Password({});
    showListenBrainz();
    if (here) (connected ? pages_->listenBrainzUser : pages_->listenBrainzToken)->focus();
    if (token.empty()) co_return;
    if (told && told->problem == ListenBrainzProblem::TokenRefused)
        setAnnounced(ListenBrainzProblemText(), tr(L"ListenBrainz_TokenRefused"));
    else if (!told || told->problem == ListenBrainzProblem::Unreachable)
        setAnnounced(ListenBrainzProblemText(), tr(L"ListenBrainz_NotChecked"));
}

void MainWindow::OnConnectListenBrainzClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    const auto token = trimmed(ListenBrainzTokenBox().Password());
    if (token.empty() || listenBrainzAsking_) return;
    ListenBrainzTokenBox().Focus(FocusState::Programmatic);
    connectListenBrainz(camel::toUtf8(token));
}

void MainWindow::OnDisconnectListenBrainzClick(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    connectListenBrainz({});
}

void MainWindow::OnListenBrainzTokenChanged(Windows::Foundation::IInspectable const&, RoutedEventArgs const&) {
    allowListenBrainz();
}

void MainWindow::OnListenBrainzTokenKeyDown(Windows::Foundation::IInspectable const& sender, Input::KeyRoutedEventArgs const& e) {
    if (e.Key() != Windows::System::VirtualKey::Enter) return;
    e.Handled(true);
    OnConnectListenBrainzClick(sender, e);
}

} // namespace winrt::CamelPlayer::implementation
