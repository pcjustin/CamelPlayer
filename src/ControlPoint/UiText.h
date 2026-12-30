// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Localized strings from Strings\<lang>\Resources.resw (docs/Plan.md §8.5).
#pragma once
#include <string>
#include <string_view>

#include "Common/AudioTypes.h"
#include "Common/settings/Settings.h"

namespace ui {

winrt::hstring tr(const wchar_t* key);
void reloadText(); // after the language changes
void useSystemTextIn(const std::string& language);
winrt::hstring textLanguage();
bool errorSaysEnough(camel::audio::ErrorCode code);
// The string `key` with {0}, {1}, … replaced by `values`.
winrt::hstring format(const wchar_t* key, std::initializer_list<std::wstring> values);
winrt::hstring errorTitle(camel::audio::ErrorCode code);
// A network player's reason for the error in full, or empty where errorTitle and the detail say it.
winrt::hstring playerErrorTitle(camel::audio::ErrorCode code, std::string_view detail = {});
winrt::hstring hqplayerErrorTitle(camel::audio::ErrorCode code);
// The same for a device on this computer.
winrt::hstring deviceErrorTitle(camel::audio::ErrorCode code, std::string_view detail);
winrt::hstring backendErrorTitle(camel::audio::ErrorCode code, std::string_view detail, camel::Backend backend);
winrt::hstring errorTitle(camel::audio::ErrorCode code, std::string_view detail, camel::Backend backend);
winrt::hstring failureText(const std::exception& e);
winrt::hstring adjustmentText(const std::string& told);
winrt::hstring utf8(const std::string& s);
std::wstring formatTime(double seconds); // m:ss or h:mm:ss
std::wstring count(int64_t n);           // 70,715
// The string `key` with the count `n` in {0}: for one, the string `key`_One, which English has in the singular.
winrt::hstring counted(const wchar_t* key, int64_t n);

} // namespace ui
