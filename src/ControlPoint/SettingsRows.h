// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace camel::server {
struct SettingsDto;
}

namespace ui {

enum class SettingsOwner : uint8_t { None, ThisComputer, Controlled };

struct RowStyles {
    winrt::Microsoft::UI::Xaml::Style row{nullptr}, card{nullptr}, title{nullptr}, note{nullptr}, heading{nullptr},
        opener{nullptr}, badge{nullptr};
};

struct RowParts {
    winrt::hstring title;
    winrt::hstring note;
    bool folds = false;
    std::vector<winrt::Microsoft::UI::Xaml::FrameworkElement> controls;
    std::vector<winrt::Microsoft::UI::Xaml::FrameworkElement> details;
    winrt::hstring words;
    winrt::hstring key;
    std::function<void()> open;
    winrt::Microsoft::UI::Xaml::FrameworkElement lead{nullptr};
    std::function<bool(const camel::server::SettingsDto&)> shownWith;
};

class SettingGroup;

struct SettingRow {
    winrt::hstring key;
    winrt::Microsoft::UI::Xaml::Controls::Border frame{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock title{nullptr}, note{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button opener{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::StackPanel text{nullptr};
    std::vector<winrt::Microsoft::UI::Xaml::FrameworkElement> controls;
    std::wstring said, words;
    SettingGroup* group = nullptr;
    std::function<bool(const camel::server::SettingsDto&)> shownWith;

    bool shown() const;
    void reveal(bool shown) const;
    void setTitle(winrt::hstring const& value) const;
    void setNote(winrt::hstring const& value);
    void setFoldedNote(winrt::hstring const& value);
    void dim(bool dimmed) const;
    std::wstring searched() const;
    void focus() const;
    void light(bool lit) const;
};

class SettingGroup {
public:
    SettingGroup(RowStyles styles, winrt::hstring const& title, winrt::hstring const& foldedNote = {});
    SettingGroup(const SettingGroup&) = delete;
    SettingGroup& operator=(const SettingGroup&) = delete;

    SettingRow& row(RowParts parts);
    void body(winrt::Microsoft::UI::Xaml::FrameworkElement const& element);
    void after(winrt::Microsoft::UI::Xaml::FrameworkElement const& element);
    void afterNote(winrt::hstring const& text);
    void clearRows();
    void allow(bool allowed);
    void settle() const;
    void unfold() const;
    void own(winrt::hstring const& computer) const;

    const winrt::Microsoft::UI::Xaml::Controls::StackPanel& element() const { return element_; }
    const winrt::Microsoft::UI::Xaml::Controls::StackPanel& rowPanel() const { return rows_; }
    const winrt::hstring& title() const { return title_; }
    const std::vector<std::unique_ptr<SettingRow>>& rows() const { return lines_; }
    bool allowed() const { return allowed_; }
    bool folds() const { return fold_ != nullptr; }

    SettingsOwner owner = SettingsOwner::None;

private:
    void follow(winrt::Microsoft::UI::Xaml::FrameworkElement const& control, const SettingRow& row);

    RowStyles styles_;
    winrt::hstring title_;
    winrt::Microsoft::UI::Xaml::Controls::StackPanel element_, heading_, rows_, after_;
    winrt::Microsoft::UI::Xaml::Controls::Border card_, badge_;
    winrt::Microsoft::UI::Xaml::Controls::Expander fold_{nullptr};
    std::vector<std::unique_ptr<SettingRow>> lines_;
    bool allowed_ = true;
    bool hasBody_ = false;
};

winrt::Microsoft::UI::Xaml::Controls::Panel
wrappingRow(const std::vector<winrt::Microsoft::UI::Xaml::FrameworkElement>& elements);
winrt::Microsoft::UI::Xaml::Controls::Button iconButton(const wchar_t* glyph, winrt::hstring const& name,
                                                        winrt::hstring const& tip);
std::wstring lowered(std::wstring text);
void show(winrt::Microsoft::UI::Xaml::UIElement const& element, bool shown);

} // namespace ui
