// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "pch.h"

#include "StartUpdate.h"

#include <CommCtrl.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "UiText.h"
#include "Common/Version.h"
#include "Common/platform/win/WideText.h"
#include "Common/util/Log.h"
#include "Server/Remote/RemoteServer.h"
#include "Server/Support/Updates.h"

namespace ui {

namespace {

namespace update = camel::server::update;
using camel::toWide;
using camel::server::IServer;
using camel::server::RemoteServer;

constexpr int kUnknown = -1;

TASKDIALOGCONFIG dialogOf(const std::wstring& title, const std::wstring& text, const std::vector<TASKDIALOG_BUTTON>& buttons) {
    TASKDIALOGCONFIG config{.cbSize = sizeof(TASKDIALOGCONFIG)};
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION;
    config.pszWindowTitle = L"CamelPlayer";
    config.pszMainInstruction = title.c_str();
    config.pszContent = text.c_str();
    config.cButtons = UINT(buttons.size());
    config.pButtons = buttons.data();
    return config;
}

void tell(const std::wstring& title, const std::wstring& text) {
    const auto close = tr(L"Update_Close");
    const std::vector<TASKDIALOG_BUTTON> buttons{{IDCLOSE, close.c_str()}};
    const auto config = dialogOf(title, text, buttons);
    TaskDialogIndirect(&config, nullptr, nullptr, nullptr);
}

bool confirmed(const std::wstring& title, const std::wstring& text, const wchar_t* confirm) {
    const auto yes = tr(confirm);
    const auto no = tr(L"Reset_Cancel");
    const std::vector<TASKDIALOG_BUTTON> buttons{{IDOK, yes.c_str()}, {IDCANCEL, no.c_str()}};
    const auto config = dialogOf(title, text, buttons);
    int chosen = IDCANCEL;
    return SUCCEEDED(TaskDialogIndirect(&config, &chosen, nullptr, nullptr)) && chosen == IDOK;
}

struct Progress {
    std::atomic<int> percent = kUnknown;
    int shown = kUnknown;
    std::function<std::wstring(int)> titleAt;
    std::function<bool()> done;
};

HRESULT CALLBACK onProgress(HWND dialog, UINT notification, WPARAM, LPARAM, LONG_PTR data) {
    auto& progress = *reinterpret_cast<Progress*>(data);
    if (notification == TDN_CREATED) SendMessageW(dialog, TDM_SET_PROGRESS_BAR_MARQUEE, TRUE, 0);
    if (notification != TDN_TIMER) return S_OK;
    if (progress.done()) {
        SendMessageW(dialog, TDM_CLICK_BUTTON, IDCANCEL, 0);
        return S_OK;
    }
    const int percent = progress.percent;
    if (percent == progress.shown) return S_OK;
    if (progress.shown == kUnknown) SendMessageW(dialog, TDM_SET_MARQUEE_PROGRESS_BAR, FALSE, 0);
    progress.shown = percent;
    SendMessageW(dialog, TDM_SET_PROGRESS_BAR_POS, WPARAM(percent), 0);
    const auto title = progress.titleAt(percent);
    SendMessageW(dialog, TDM_SET_ELEMENT_TEXT, TDE_MAIN_INSTRUCTION, reinterpret_cast<LPARAM>(title.c_str()));
    return S_OK;
}

template <class Result>
std::optional<Result> shownWhile(const std::wstring& title, const std::wstring& text, Progress& progress,
                                 std::future<Result> work, const std::function<void()>& stop) {
    progress.done = [&work] { return work.wait_for(std::chrono::seconds(0)) == std::future_status::ready; };
    const auto cancel = tr(L"Reset_Cancel");
    const std::vector<TASKDIALOG_BUTTON> buttons{{IDCANCEL, cancel.c_str()}};
    auto config = dialogOf(title, text, buttons);
    config.dwFlags |= TDF_CALLBACK_TIMER | TDF_SHOW_MARQUEE_PROGRESS_BAR;
    config.pfCallback = onProgress;
    config.lpCallbackData = reinterpret_cast<LONG_PTR>(&progress);
    TaskDialogIndirect(&config, nullptr, nullptr, nullptr);
    if (progress.done()) return work.get();
    stop();
    try {
        work.get();
    } catch (const std::exception& e) {
        camel::log::info("update: stopped: %s", e.what());
    }
    return std::nullopt;
}

std::string versionOnceBack(const RemoteServer& server, const camel::server::CancellationToken& stopped) {
    constexpr auto kLookAgain = std::chrono::milliseconds(200);
    for (bool lost = false; !stopped.cancelled(); std::this_thread::sleep_for(kLookAgain)) {
        const auto link = server.link();
        if (link == IServer::Link::Refused) return {};
        const auto running = server.serverVersion();
        if (link == IServer::Link::Lost)
            lost = true;
        else if (lost && !running.empty())
            return running;
    }
    return {};
}

std::wstring lines(const nlohmann::json& names) {
    std::wstring list;
    for (const auto& name : names) list += (list.empty() ? L"" : L"\n") + toWide(name.get<std::string>());
    return list;
}

void askServerToUpdate(const RemoteServer::Options& options, const std::wstring& name) {
    const std::wstring title(format(L"UpdateServer_FailedTitle", {name}));
    camel::server::CancellationToken stopped;
    std::atomic<std::shared_ptr<RemoteServer>> server;
    const auto stop = [&] {
        stopped.cancel();
        if (const auto asked = server.load()) asked->shutdown();
    };
    Progress asking;
    const auto state = shownWhile<nlohmann::json>(title, std::wstring(tr(L"Update_Checking")), asking,
                                                  std::async(std::launch::async,
                                                             [&] {
                                                                 const auto asked = std::make_shared<RemoteServer>(options);
                                                                 server = asked;
                                                                 if (stopped.cancelled()) asked->shutdown();
                                                                 return asked->serverUpdate();
                                                             }),
                                                  stop);
    if (!state) return;
    if (state->at("release").is_null()) {
        tell(std::wstring(format(L"UpdateServer_UpToDateTitle", {name})),
             std::wstring(format(L"UpdateServer_UpToDateText", {toWide(state->value("version", std::string()))})));
        return;
    }
    const auto version = state->at("release").value("version", std::string());
    if (state->value("administrator", false)) {
        tell(std::wstring(format(L"UpdateServer_AdministratorTitle", {name})),
             std::wstring(format(L"UpdateServer_AdministratorText", {toWide(version)})));
        return;
    }
    std::wstring text(tr(L"UpdateServer_Text"));
    const std::pair<const char*, const wchar_t*> stops[] = {{"playing", L"UpdateServer_Playing"},
                                                            {"connected", L"UpdateServer_Connected"}};
    for (const auto& [key, said] : stops)
        if (const auto names = lines(state->value(key, nlohmann::json::array())); !names.empty())
            text += L"\n\n" + std::wstring(format(said, {names}));
    if (!confirmed(std::wstring(format(L"UpdateServer_Title", {name, toWide(version)})), text, L"UpdateServer_Button")) return;
    Progress installing;
    const auto running =
        shownWhile<std::string>(title, std::wstring(format(L"UpdateServer_Started", {name, toWide(version)})), installing,
                                std::async(std::launch::async,
                                           [&] {
                                               const auto asked = server.load();
                                               asked->updateServer();
                                               return versionOnceBack(*asked, stopped);
                                           }),
                                stop);
    if (running && !running->empty() && update::parseVersion(*running) < update::parseVersion(version))
        tell(title, std::wstring(format(L"UpdateServer_Undone", {name, toWide(*running), toWide(version)})));
}

bool installHere(const std::filesystem::path& data, const wchar_t*& failure) {
    failure = L"Update_CheckFailed";
    camel::server::CancellationToken stopped;
    const auto stop = [&stopped] { stopped.cancel(); };
    using Found = std::optional<update::Release>;
    Progress checking;
    const auto found = shownWhile<Found>(
        std::wstring(tr(L"Control_UpdateThis")), std::wstring(tr(L"Update_Checking")), checking,
        std::async(std::launch::async, [stopped] { return update::check(CAMEL_VERSION_STRING, stopped); }), stop);
    if (!found) return false;
    if (!*found) {
        tell(std::wstring(tr(L"Control_UpdateThis")), std::wstring(tr(L"Update_UpToDate")));
        return false;
    }
    failure = L"Update_DownloadFailed";
    const auto& release = **found;
    const auto version = toWide(release.version);
    Progress downloading;
    downloading.titleAt = [&version](int percent) {
        return std::wstring(format(L"Update_Downloading", {version, std::to_wstring(percent) + L"%"}));
    };
    const auto prepared =
        shownWhile<update::Prepared>(std::wstring(format(L"Update_Downloading", {version, L""})),
                                     std::wstring(format(L"Update_AvailableText", {L"" CAMEL_VERSION_STRING})), downloading,
                                     std::async(std::launch::async,
                                                [&] {
                                                    return update::prepare(
                                                        release,
                                                        [&downloading](uint64_t done, uint64_t total) {
                                                            if (total > 0) downloading.percent = int(done * 100 / total);
                                                        },
                                                        stopped);
                                                }),
                                     stop);
    if (!prepared) return false;
    failure = L"Update_StartFailed";
    update::startUpdater(update::programDirectory(), *prepared, data, release.version, CAMEL_VERSION_STRING);
    camel::log::info("update: CamelUpdater takes over to install %s", release.version.c_str());
    return true;
}

} // namespace

void updateServerAtStart(const camel::ControlledServer& server, const std::string& token) {
    const auto name = toWide(server.name);
    RemoteServer::Options options;
    options.host = server.host;
    options.port = server.port;
    options.token = token;
    options.anyVersion = true;
    try {
        askServerToUpdate(options, name);
    } catch (const std::exception& e) {
        camel::log::warn("update of the Server: %s", e.what());
        tell(std::wstring(format(L"UpdateServer_FailedTitle", {name})),
             std::wstring(format(L"UpdateServer_Failed", {name, std::wstring(failureText(e))})));
    }
}

bool updateThisAtStart(const std::filesystem::path& data) {
    const wchar_t* failure = nullptr;
    try {
        return installHere(data, failure);
    } catch (const std::exception& e) {
        camel::log::warn("update: %s", e.what());
        const std::wstring reason(failureText(e));
        const bool download = failure == std::wstring_view(L"Update_DownloadFailed");
        tell(std::wstring(download ? tr(L"Update_DownloadFailedTitle") : tr(L"Control_UpdateThis")),
             download ? reason : std::wstring(format(failure, {reason})));
        return false;
    }
}

void confirmInstalledUpdate(const std::filesystem::path& data) {
    const auto result = update::readResult(data);
    if (result && result->kind == update::Result::Kind::Installed && result->version == CAMEL_VERSION_STRING)
        update::signalStarted(data);
}

} // namespace ui
