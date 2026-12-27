// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include "Common/settings/Settings.h"
#include "Server/Api/ServerApi.h"

namespace winrt::CamelPlayer::implementation {

struct MainWindow;

namespace mainwindow {

struct RateControls {
    Microsoft::UI::Xaml::Controls::ComboBox rate, multiple, quality, phase, passband, dsdRate, modulator, dsdUpsampling,
        dsdMultiple;
    Microsoft::UI::Xaml::Controls::ToggleSwitch pcmAsDsd;
    Microsoft::UI::Xaml::Controls::ComboBox pcmDsdRate;
    Microsoft::UI::Xaml::Controls::ToggleSwitch dspOnDsd;
    Microsoft::UI::Xaml::Controls::ComboBox dsd, maxRate, maxDsd;
    Microsoft::UI::Xaml::Controls::NumberBox predecode, silence, release;
};

RateControls rateControls(MainWindow& window, camel::Backend backend);

struct RateRules {
    bool rate = false, multiple = false, quality = false, shape = false, dsdRate = false, dsd = false, upsampling = false,
         dsdMultiple = false, pcmAsDsd = false, pcmDsdRate = false, dspOnDsd = false, dspOnDsdShown = false;
};

template <class T> RateRules rateRules(const T& t, bool enabled, bool mono) {
    using namespace camel;
    const auto& d = t.dsdUpsampling;
    RateRules rules;
    rules.dsd = enabled && t.dsdOutput != DsdOutput::Pcm;
    rules.upsampling = rules.dsd && d.mode != DsdUpsampling::Off;
    rules.pcmAsDsd = rules.upsampling && d.pcm;
    rules.rate = enabled && !rules.pcmAsDsd;
    rules.multiple = rules.rate && !t.fixedRate && t.upsampling == Upsampling::IntegerMultiple;
    rules.quality = enabled;
    rules.shape = enabled && t.filter.quality != ResampleQuality::Quick;
    rules.dsdRate = !enabled || (!t.fixedRate && t.upsampling == Upsampling::Off);
    rules.dsdMultiple = rules.upsampling && d.mode == DsdUpsampling::Multiple;
    rules.pcmDsdRate = rules.pcmAsDsd && d.mode == DsdUpsampling::Multiple;
    rules.dspOnDsd = rules.dsd && !rules.upsampling && !mono;
    rules.dspOnDsdShown = t.dspOnDsd || d.mode != DsdUpsampling::Off || mono;
    return rules;
}

RateRules rateRules(const camel::server::SettingsDto& settings, camel::Backend backend);

} // namespace mainwindow
} // namespace winrt::CamelPlayer::implementation
