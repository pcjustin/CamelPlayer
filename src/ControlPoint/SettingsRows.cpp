// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "pch.h"

#include "SettingsRows.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <ranges>

#include <winrt/Microsoft.UI.Xaml.Documents.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>

#include "ThemeBrush.h"
#include "UiText.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using Automation::AutomationProperties;
using Windows::Foundation::Size;

namespace ui {
namespace {

constexpr float kUnbounded = std::numeric_limits<float>::infinity();
constexpr float kGap = 16, kLeastText = 200, kBeneath = 8, kWrapGap = 8;

struct RowPanel : PanelT<RowPanel> {
    Size MeasureOverride(Size const& available) {
        const auto text = Children().GetAt(0);
        const auto controls = Children().GetAt(1);
        controls.Measure({kUnbounded, kUnbounded});
        const float wanted = controls.DesiredSize().Width;
        beside_ = wanted <= 0 || wanted + kGap + kLeastText <= available.Width;
        if (beside_) {
            text.Measure({std::max(0.0F, available.Width - (wanted > 0 ? wanted + kGap : 0)), kUnbounded});
        } else {
            text.Measure({available.Width, kUnbounded});
            controls.Measure({available.Width, kUnbounded});
        }
        const float first = text.DesiredSize().Height, second = controls.DesiredSize().Height;
        const float width = std::isfinite(available.Width) ? available.Width : text.DesiredSize().Width + kGap + wanted;
        return {width, beside_ ? std::max(first, second) : first + kBeneath + second};
    }

    Size ArrangeOverride(Size const& final) {
        const auto text = Children().GetAt(0);
        const auto controls = Children().GetAt(1);
        const auto first = text.DesiredSize(), second = controls.DesiredSize();
        if (beside_) {
            const float room = std::max(0.0F, final.Width - (second.Width > 0 ? second.Width + kGap : 0));
            text.Arrange({0, (final.Height - first.Height) / 2, room, first.Height});
            controls.Arrange({final.Width - second.Width, (final.Height - second.Height) / 2, second.Width, second.Height});
        } else {
            text.Arrange({0, 0, final.Width, first.Height});
            controls.Arrange({0, first.Height + kBeneath, final.Width, second.Height});
        }
        return final;
    }

private:
    bool beside_ = true;
};

struct WrappingPanel : PanelT<WrappingPanel> {
    Size MeasureOverride(Size const& available) {
        for (const auto& child : Children()) child.Measure({available.Width, kUnbounded});
        return place(available.Width, false);
    }

    Size ArrangeOverride(Size const& final) {
        place(final.Width, true);
        return final;
    }

private:
    Size place(float width, bool arrange) {
        std::vector<UIElement> line;
        float used = 0, height = 0, top = 0, widest = 0;
        const auto finish = [&] {
            float left = 0;
            for (const auto& child : line) {
                const auto size = child.DesiredSize();
                if (arrange) child.Arrange({left, top + (height - size.Height) / 2, size.Width, size.Height});
                left += size.Width + kWrapGap;
            }
            widest = std::max(widest, used);
            top += height;
            line.clear();
            used = height = 0;
        };
        for (const auto& child : Children()) {
            const auto size = child.DesiredSize();
            if (size.Width <= 0) {
                if (arrange) child.Arrange({0, 0, 0, 0});
                continue;
            }
            if (!line.empty() && used + kWrapGap + size.Width > width + 0.5F) {
                finish();
                top += kWrapGap;
            }
            used += (line.empty() ? 0 : kWrapGap) + size.Width;
            height = std::max(height, size.Height);
            line.push_back(child);
        }
        finish();
        return {widest, top};
    }
};

size_t firstSentence(std::wstring_view text) {
    const size_t end = std::min(text.find(L'。'), text.find(L". "));
    return end == std::wstring_view::npos || end + 2 >= text.size() ? std::wstring_view::npos : end + 1;
}

void foldNote(TextBlock const& note, hstring const& text) {
    const std::wstring whole(text);
    const size_t end = firstSentence(whole);
    if (end == std::wstring::npos) {
        note.Text(text);
        return;
    }
    Documents::Run words;
    Documents::Run label;
    Documents::Hyperlink link;
    link.Inlines().Append(label);
    note.Inlines().Clear();
    note.Inlines().Append(words);
    note.Inlines().Append(link);
    const auto unfold = [words, label, first = whole.substr(0, end), whole](bool open) {
        words.Text(hstring((open ? whole : first) + L" "));
        label.Text(tr(open ? L"Settings_LessInfo" : L"Settings_MoreInfo"));
    };
    unfold(false);
    link.Click([unfold, open = false](auto&&, auto&&) mutable { unfold(open = !open); });
}

bool takesName(FrameworkElement const& control) {
    return control.try_as<ComboBox>() || control.try_as<NumberBox>() || control.try_as<ToggleSwitch>() ||
           control.try_as<TextBox>();
}

void nameControl(FrameworkElement const& control, hstring const& title) {
    if (const auto toggle = control.try_as<ToggleSwitch>()) {
        toggle.OnContent(box_value(L""));
        toggle.OffContent(box_value(L""));
        toggle.MinWidth(0);
        toggle.Margin(ThicknessHelper::FromLengths(0, 0, -12, 0));
    } else if (const auto combo = control.try_as<ComboBox>()) {
        combo.MinWidth(160);
    } else if (const auto number = control.try_as<NumberBox>()) {
        number.Width(140);
    }
    if (takesName(control) && AutomationProperties::GetName(control).empty()) AutomationProperties::SetName(control, title);
}

void hideWhenEmpty(FrameworkElement const& element) {
    const auto text = element.try_as<TextBlock>();
    if (!text) return;
    text.RegisterPropertyChangedCallback(TextBlock::TextProperty(), [](DependencyObject const& sender, auto&&) {
        const auto changed = sender.as<TextBlock>();
        show(changed, !changed.Text().empty());
    });
    if (text.Text().empty()) show(text, false);
}

} // namespace

std::wstring lowered(std::wstring text) {
    if (!text.empty()) CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
    return text;
}

void show(UIElement const& element, bool shown) {
    element.Visibility(shown ? Visibility::Visible : Visibility::Collapsed);
}

Panel wrappingRow(const std::vector<FrameworkElement>& elements) {
    const auto panel = make<WrappingPanel>().as<Panel>();
    for (const auto& element : elements) panel.Children().Append(element);
    return panel;
}

Button iconButton(const wchar_t* glyph, hstring const& name, hstring const& tip) {
    FontIcon icon;
    icon.Glyph(glyph);
    icon.FontSize(14);
    Button button;
    button.Content(icon);
    button.MinHeight(32);
    ToolTipService::SetToolTip(button, box_value(tip));
    AutomationProperties::SetName(button, name);
    return button;
}

bool SettingRow::shown() const {
    return frame.Visibility() == Visibility::Visible;
}

void SettingRow::reveal(bool visible) const {
    if (visible == shown()) return;
    show(frame, visible);
    group->settle();
}

void SettingRow::setTitle(hstring const& value) const {
    if (title.Text() == value) return;
    title.Text(value);
    if (opener) AutomationProperties::SetName(opener, value);
    if (controls.size() == 1 && takesName(controls.front())) AutomationProperties::SetName(controls.front(), value);
}

void SettingRow::light(bool lit) const {
    if (lit)
        frame.Background(themeBrush(frame, L"SystemFillColorAttentionBackgroundBrush"));
    else
        frame.ClearValue(Border::BackgroundProperty());
}

void SettingRow::setNote(hstring const& value) {
    said = value;
    if (note.Text() != value) note.Text(value);
    show(note, !value.empty());
    if (opener) AutomationProperties::SetHelpText(opener, value);
}

void SettingRow::setFoldedNote(hstring const& value) {
    if (said == value) return;
    said = value;
    foldNote(note, value);
    show(note, !value.empty());
}

void SettingRow::dim(bool dimmed) const {
    text.Opacity(dimmed ? 0.5 : 1.0);
}

std::wstring SettingRow::searched() const {
    std::wstring all = std::wstring(title.Text()) + L' ' + said + L' ' + words;
    for (const auto& control : controls) {
        if (const auto combo = control.try_as<ComboBox>()) {
            for (const auto& item : combo.Items()) {
                const auto held = item.try_as<ComboBoxItem>();
                all += L' ' + std::wstring(unbox_value_or<hstring>(held ? held.Content() : item, {}));
            }
        } else if (const auto button = control.try_as<Primitives::ButtonBase>()) {
            all += L' ' + std::wstring(unbox_value_or<hstring>(button.Content(), {}));
        }
    }
    return lowered(std::move(all));
}

void SettingRow::focus() const {
    if (opener) {
        opener.Focus(FocusState::Programmatic);
        return;
    }
    for (const auto& element : controls) {
        if (const auto control = element.try_as<Control>(); control && control.Focus(FocusState::Programmatic)) return;
        const auto within = Input::FocusManager::FindFirstFocusableElement(element).try_as<Control>();
        if (within && within.Focus(FocusState::Programmatic)) return;
    }
    if (const auto first = Input::FocusManager::FindFirstFocusableElement(frame).try_as<Control>())
        first.Focus(FocusState::Programmatic);
}

SettingGroup::SettingGroup(RowStyles styles, hstring const& title, hstring const& foldedNote)
    : styles_(std::move(styles)), title_(title) {
    element_.Margin(ThicknessHelper::FromLengths(0, 14, 0, 0));
    TextBlock text;
    text.Style(styles_.heading);
    text.Text(title);
    badge_.Style(styles_.badge);
    TextBlock computer;
    computer.Style(Application::Current().Resources().Lookup(box_value(L"CaptionTextBlockStyle")).as<Style>());
    badge_.Child(computer);
    show(badge_, false);
    heading_.Orientation(Orientation::Horizontal);
    heading_.Spacing(8);
    heading_.Margin(ThicknessHelper::FromLengths(0, 0, 0, 8));
    heading_.Children().Append(text);
    heading_.Children().Append(badge_);
    show(text, !title.empty());
    show(heading_, !title.empty() && foldedNote.empty());
    element_.Children().Append(heading_);
    if (foldedNote.empty()) {
        card_.Style(styles_.card);
        card_.Child(rows_);
        element_.Children().Append(card_);
    } else {
        StackPanel header;
        header.Margin(ThicknessHelper::FromLengths(0, 10, 0, 10));
        TextBlock name;
        name.Style(styles_.title);
        name.Text(title);
        TextBlock note;
        note.Style(styles_.note);
        note.Text(foldedNote);
        header.Children().Append(name);
        header.Children().Append(note);
        fold_ = Expander();
        fold_.Header(header);
        fold_.HorizontalAlignment(HorizontalAlignment::Stretch);
        fold_.HorizontalContentAlignment(HorizontalAlignment::Stretch);
        fold_.Padding(ThicknessHelper::FromUniformLength(0));
        fold_.Content(rows_);
        AutomationProperties::SetName(fold_, title);
        element_.Children().Append(fold_);
    }
    element_.Children().Append(after_);
}

SettingRow& SettingGroup::row(RowParts parts) {
    auto line = std::make_unique<SettingRow>();
    line->key = parts.key.empty() ? parts.title : parts.key;
    line->words = parts.words;
    line->controls = parts.controls;
    line->group = this;
    line->shownWith = parts.shownWith;
    line->title = TextBlock();
    line->title.Style(styles_.title);
    line->title.Text(parts.title);
    line->note = TextBlock();
    line->note.Style(styles_.note);
    line->said = parts.note;
    if (parts.folds)
        foldNote(line->note, parts.note);
    else
        line->note.Text(parts.note);
    show(line->note, !parts.note.empty());
    line->text = StackPanel();
    line->text.Children().Append(line->title);
    line->text.Children().Append(line->note);
    for (const auto& detail : parts.details) {
        hideWhenEmpty(detail);
        line->text.Children().Append(detail);
    }
    for (const auto& control : parts.controls) nameControl(control, parts.title);
    auto beside = parts.controls;
    if (parts.open) {
        FontIcon chevron;
        chevron.Glyph(L"\xE76C");
        chevron.FontSize(12);
        chevron.IsHitTestVisible(false);
        AutomationProperties::SetAccessibilityView(chevron, Automation::Peers::AccessibilityView::Raw);
        beside.push_back(chevron);
    }
    const auto panel = make<RowPanel>().as<Panel>();
    panel.Margin(ThicknessHelper::FromLengths(parts.lead ? 4 : 16, 10, 16, 10));
    panel.Children().Append(line->text);
    panel.Children().Append(wrappingRow(beside));
    Grid inside;
    if (parts.open) {
        line->opener = Button();
        line->opener.Style(styles_.opener);
        AutomationProperties::SetName(line->opener, parts.title);
        AutomationProperties::SetHelpText(line->opener, parts.note);
        line->opener.Click([open = parts.open](auto&&, auto&&) { open(); });
        line->text.IsHitTestVisible(false);
        for (const auto& child : line->text.Children())
            AutomationProperties::SetAccessibilityView(child, Automation::Peers::AccessibilityView::Raw);
        inside.Children().Append(line->opener);
    }
    if (parts.lead) {
        ColumnDefinition grip;
        grip.Width(GridLengthHelper::Auto());
        inside.ColumnDefinitions().Append(grip);
        inside.ColumnDefinitions().Append(ColumnDefinition());
        if (line->opener) Grid::SetColumn(line->opener, 1);
        Grid::SetColumn(panel, 1);
        inside.Children().Append(parts.lead);
    }
    inside.Children().Append(panel);
    line->frame = Border();
    line->frame.Style(styles_.row);
    line->frame.Child(inside);
    rows_.Children().Append(line->frame);
    auto& kept = *lines_.emplace_back(std::move(line));
    if (parts.controls.size() == 1) follow(parts.controls.front(), kept);
    return kept;
}

void SettingGroup::follow(FrameworkElement const& control, const SettingRow& row) {
    const auto frame = make_weak(row.frame);
    const auto text = make_weak(row.text);
    const auto shownAs = [this, frame](DependencyObject const& sender, auto&&) {
        const auto border = frame.get();
        if (!border) return;
        border.Visibility(sender.as<UIElement>().Visibility());
        settle();
    };
    control.RegisterPropertyChangedCallback(UIElement::VisibilityProperty(), shownAs);
    shownAs(control, nullptr);
    if (const auto usable = control.try_as<Control>(); usable && !usable.try_as<Primitives::ButtonBase>()) {
        const auto enabledAs = [text](DependencyObject const& sender, auto&&) {
            if (const auto panel = text.get()) panel.Opacity(sender.as<Control>().IsEnabled() ? 1.0 : 0.5);
        };
        usable.RegisterPropertyChangedCallback(Control::IsEnabledProperty(), enabledAs);
        enabledAs(usable, nullptr);
    }
}

void SettingGroup::body(FrameworkElement const& element) {
    rows_.Children().Append(element);
    hasBody_ = true;
}

void SettingGroup::after(FrameworkElement const& element) {
    after_.Children().Append(element);
}

void SettingGroup::afterNote(hstring const& text) {
    TextBlock note;
    note.Style(styles_.note);
    note.Margin(ThicknessHelper::FromLengths(0, 6, 0, 0));
    note.Text(text);
    after_.Children().Append(note);
}

void SettingGroup::clearRows() {
    lines_.clear();
    rows_.Children().Clear();
}

void SettingGroup::allow(bool allowed) {
    allowed_ = allowed;
    settle();
}

void SettingGroup::settle() const {
    bool any = false;
    for (const auto& line : lines_) {
        if (!line->shown()) continue;
        line->frame.BorderThickness(ThicknessHelper::FromLengths(0, any ? 1 : 0, 0, 0));
        any = true;
    }
    const bool held = any || hasBody_;
    if (fold_)
        show(fold_, held);
    else
        show(card_, held);
    show(element_, allowed_ && (held || after_.Children().Size() > 0));
}

void SettingGroup::unfold() const {
    if (fold_) fold_.IsExpanded(true);
}

void SettingGroup::own(hstring const& computer) const {
    badge_.Child().as<TextBlock>().Text(computer);
    show(badge_, !computer.empty());
    show(heading_, (!title_.empty() && !fold_) || !computer.empty());
}

} // namespace ui
