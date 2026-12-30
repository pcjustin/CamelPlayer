// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "pch.h"

#include "UiText.h"

#include "Common/util/Log.h"
#include "Common/util/ReasonedError.h"
#include "OutputBridge/OutputChoices.h"
#include "OutputBridge/PaceCheck.h"
#include "Server/Network/AirPlay.h"
#include "Substitute.h"

namespace ui {

namespace {

winrt::Microsoft::Windows::ApplicationModel::Resources::ResourceLoader& loader() {
    static winrt::Microsoft::Windows::ApplicationModel::Resources::ResourceLoader current;
    return current;
}

} // namespace

void reloadText() {
    loader() = {};
}

void useSystemTextIn(const std::string& language) {
    std::wstring languages(winrt::to_hstring(language));
    languages.push_back(L'\0');
    const auto* const chosen = language.empty() ? nullptr : languages.c_str();
    ULONG count = 0;
    if (!SetProcessPreferredUILanguages(MUI_LANGUAGE_NAME, chosen, &count) ||
        !SetThreadPreferredUILanguages(MUI_LANGUAGE_NAME, chosen, &count))
        camel::log::warn("system text in \"%s\" refused: error %lu", language.c_str(), GetLastError());
}

winrt::hstring textLanguage() {
    using winrt::Microsoft::Windows::ApplicationModel::Resources::ResourceManager;
    try {
        return ResourceManager().MainResourceMap().GetValue(L"Resources/Smart_Empty").QualifierValues().Lookup(L"Language");
    } catch (const winrt::hresult_error& e) {
        camel::log::warn("the language of the text unknown: 0x%08X", static_cast<unsigned>(e.code()));
        return L"en-US";
    }
}

winrt::hstring tr(const wchar_t* key) {
    try {
        auto s = loader().GetString(key);
        return s.empty() ? winrt::hstring(key) : s;
    } catch (...) {
        return winrt::hstring(key);
    }
}

winrt::hstring format(const wchar_t* key, std::initializer_list<std::wstring> values) {
    return winrt::hstring(substitute(std::wstring(tr(key)), values));
}

winrt::hstring errorTitle(camel::audio::ErrorCode code) {
    using camel::audio::ErrorCode;
    switch (code) {
    case ErrorCode::FileOpen:
        return tr(L"Error_FileOpen");
    case ErrorCode::UnsupportedStream:
        return tr(L"Error_UnsupportedStream");
    case ErrorCode::DecodeFailed:
        return tr(L"Error_DecodeFailed");
    case ErrorCode::SeekFailed:
        return tr(L"Error_SeekFailed");
    case ErrorCode::DeviceNotFound:
        return tr(L"Error_DeviceNotFound");
    case ErrorCode::DeviceInUse:
        return tr(L"Error_DeviceInUse");
    case ErrorCode::DeviceLost:
        return tr(L"Error_DeviceLost");
    case ErrorCode::FormatNotSupported:
        return tr(L"Error_FormatNotSupported");
    case ErrorCode::DriverError:
        return tr(L"Error_DriverError");
    case ErrorCode::AccessDenied:
        return tr(L"Error_AccessDenied");
    case ErrorCode::DeviceChanged:
        return tr(L"Error_DeviceChanged");
    case ErrorCode::TooSlow:
        return tr(L"Error_TooSlow");
    case ErrorCode::CannotKeepUp:
        return tr(L"Error_CannotKeepUp");
    case ErrorCode::Other:
        break;
    }
    return tr(L"Error_Other");
}

bool errorSaysEnough(camel::audio::ErrorCode code) {
    using camel::audio::ErrorCode;
    return code != ErrorCode::Other && code != ErrorCode::DriverError;
}

winrt::hstring playerErrorTitle(camel::audio::ErrorCode code, std::string_view detail) {
    using camel::audio::ErrorCode;
    if (code == ErrorCode::AccessDenied && detail == camel::server::airplay::kNotAllowedOnReceiver)
        return tr(L"Error_ReceiverNotAllowed");
    if (code == ErrorCode::AccessDenied && detail == camel::server::airplay::kMacRefused) return tr(L"Error_MacRefuses");
    switch (code) {
    case ErrorCode::DeviceInUse:
        return tr(L"Error_PlayerInUse");
    case ErrorCode::DeviceLost:
        return tr(L"Error_PlayerLost");
    case ErrorCode::DriverError:
        return tr(L"Error_PlayerDidNotPlay");
    case ErrorCode::AccessDenied:
        return tr(L"Error_ReceiverRefuses");
    case ErrorCode::DeviceChanged:
        return tr(L"Error_ReceiverRegrouped");
    default:
        return {};
    }
}

winrt::hstring hqplayerErrorTitle(camel::audio::ErrorCode code) {
    using camel::audio::ErrorCode;
    switch (code) {
    case ErrorCode::DeviceInUse:
        return tr(L"Error_HQPlayerInUse");
    case ErrorCode::DeviceNotFound:
    case ErrorCode::DeviceLost:
        return tr(L"Error_HQPlayerLost");
    case ErrorCode::DriverError:
        return tr(L"Error_HQPlayerOutput");
    case ErrorCode::AccessDenied:
        return tr(L"Error_HQPlayerNetworkControl");
    default:
        return {};
    }
}

winrt::hstring deviceErrorTitle(camel::audio::ErrorCode code, std::string_view detail) {
    if (code == camel::audio::ErrorCode::DriverError && detail == camel::audio::kDeviceRunsFast)
        return tr(L"Error_DeviceRunsFast");
    return {};
}

winrt::hstring backendErrorTitle(camel::audio::ErrorCode code, std::string_view detail, camel::Backend backend) {
    if (backend == camel::Backend::HQPlayer) return hqplayerErrorTitle(code);
    return camel::isNetworkPlayer(backend) ? playerErrorTitle(code, detail) : deviceErrorTitle(code, detail);
}

winrt::hstring errorTitle(camel::audio::ErrorCode code, std::string_view detail, camel::Backend backend) {
    const auto reason = backendErrorTitle(code, detail, backend);
    return reason.empty() ? errorTitle(code) : reason;
}

winrt::hstring failureText(const std::exception& e) {
    const auto* known = dynamic_cast<const camel::ReasonedError*>(&e);
    return tr(utf8(camel::failureKey(known ? known->reason : std::string())).c_str());
}

winrt::hstring adjustmentText(const std::string& told) {
    const auto adjustment = camel::audio::adjustmentOf(told);
    if (!adjustment) return utf8(told);
    std::wstring key(utf8(adjustment->setting));
    std::ranges::replace(key, L'.', L'/');
    auto setting = tr(key.c_str());
    if (adjustment->requested.empty()) return setting;
    const auto value = [](const std::string& text) {
        const auto word = camel::audio::adjustmentValueKey(text);
        return std::wstring(word.empty() ? utf8(text) : tr(utf8(word).c_str()));
    };
    return format(L"Adjusted_Line", {std::wstring(setting), value(adjustment->requested), value(adjustment->active)});
}

winrt::hstring utf8(const std::string& s) {
    return winrt::to_hstring(s);
}

std::wstring formatTime(double seconds) {
    if (seconds < 0) seconds = 0;
    const auto total = unsigned(seconds);
    wchar_t buf[32];
    if (total >= 3600)
        swprintf(buf, 32, L"%u:%02u:%02u", total / 3600, total / 60 % 60, total % 60);
    else
        swprintf(buf, 32, L"%u:%02u", total / 60, total % 60);
    return buf;
}

std::wstring count(int64_t n) {
    std::wstring text = std::to_wstring(n);
    for (auto at = int64_t(text.size()) - 3; at > 0; at -= 3) text.insert(size_t(at), L",");
    return text;
}

winrt::hstring counted(const wchar_t* key, int64_t n) {
    const std::wstring one = std::wstring(key) + L"_One";
    return format(n == 1 ? one.c_str() : key, {count(n)});
}

} // namespace ui
