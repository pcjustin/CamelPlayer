// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Common/AudioTypes.h"
#include "Common/settings/Settings.h"
#include "SettingsRows.h"

namespace ui {

enum class SettingsPlace : uint8_t {
    Library,
    Outputs,
    Playback,
    Dsp,
    Interface,
    Connections,
    About,
    Output,
    ReplayGain,
    Eq,
    Crossfeed,
    Convolution,
    Hotkeys
};

inline constexpr size_t kSettingsCategories = 7;

struct OutputKey {
    camel::Backend backend = camel::Backend::Wasapi;
    std::string id;
    bool operator==(const OutputKey&) const = default;
};

struct SettingsPage {
    winrt::hstring title, note;
    std::optional<SettingsPlace> up;
    SettingsOwner owner = SettingsOwner::None;
    winrt::Microsoft::UI::Xaml::Controls::StackPanel body;
    std::vector<std::shared_ptr<SettingGroup>> groups;
};

struct SettingsHit {
    SettingsPlace place = SettingsPlace::Library;
    std::optional<OutputKey> output;
    winrt::hstring title, trail, key;
};

struct ChainStep {
    camel::audio::DspNode node = camel::audio::DspNode::Eq;
    SettingRow* row = nullptr;
    winrt::Microsoft::UI::Xaml::Controls::ToggleSwitch use{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button grip{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::MenuFlyoutItem up{nullptr}, down{nullptr};
};

struct ChainDrag {
    size_t from = 0, to = 0;
    double pressedAt = 0;
    bool pressed = false, moved = false;
};

struct SettingsPages {
    RowStyles styles;
    std::map<SettingsPlace, SettingsPage> pages;
    std::vector<winrt::Microsoft::UI::Xaml::Controls::TextBlock> categories;
    SettingsPlace place = SettingsPlace::Library;
    std::optional<OutputKey> output, dspOutput;
    bool narrow = false, listShown = false, choosing = false;
    std::vector<SettingsHit> hits;
    winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer lightTimer{nullptr};
    winrt::weak_ref<winrt::Microsoft::UI::Xaml::Controls::Border> lit;

    std::shared_ptr<SettingGroup> folders, fileCheck, refresh, outputsReset, status, hotkeys, chain;
    std::vector<std::pair<std::shared_ptr<SettingGroup>, std::function<bool(camel::Backend)>>> outputGroups;
    std::map<camel::Backend, winrt::Microsoft::UI::Xaml::Controls::NumberBox> groupDelays;
    std::vector<SettingRow*> statusRows;
    winrt::Microsoft::UI::Xaml::Controls::StackPanel outputList;
    std::vector<std::shared_ptr<SettingGroup>> outputKinds;
    std::wstring shownOutputs;

    SettingRow *analysisHours = nullptr, *statusIdle = nullptr, *volume = nullptr, *dspSetUp = nullptr, *perOutput = nullptr,
               *chainGain = nullptr, *chainMono = nullptr, *dspNow = nullptr, *loudness = nullptr, *accent = nullptr,
               *startWithWindows = nullptr, *role = nullptr, *ownName = nullptr, *deviceName = nullptr, *allowControl = nullptr,
               *codeRequired = nullptr, *paired = nullptr, *data = nullptr, *airplayChannels = nullptr, *listenBrainz = nullptr,
               *listenBrainzToken = nullptr, *listenBrainzUser = nullptr;

    winrt::Microsoft::UI::Xaml::Controls::ComboBox dspOutputs{nullptr}, chainGainMode{nullptr};
    std::vector<OutputKey> dspChoices;
    std::array<ChainStep, 3> steps;
    camel::audio::DspOrder order = camel::audio::kDefaultDspOrder;
    ChainDrag drag;
    winrt::Microsoft::UI::Xaml::Controls::Button copyDsp{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::MenuFlyout copyDspMenu{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::MenuFlyoutItem deletePreset{nullptr};
};

} // namespace ui
