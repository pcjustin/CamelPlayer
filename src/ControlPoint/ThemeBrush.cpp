// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "pch.h"

#include "ThemeBrush.h"

#include <winrt/Windows.UI.ViewManagement.h>

#include <algorithm>
#include <array>
#include <memory>
#include <string_view>
#include <vector>

using namespace winrt;
using namespace Microsoft::UI::Xaml;

namespace ui {

bool highContrast() {
    static const Windows::UI::ViewManagement::AccessibilitySettings accessibility;
    return accessibility.HighContrast();
}

namespace {

using Windows::UI::ViewManagement::UISettings;

// One instance for the system colours and their changes: an instance raises ColorValuesChanged only while it lives.
UISettings& systemColors() {
    static UISettings settings;
    return settings;
}

// `key` in the theme dictionary `theme` of `dictionary` or of a dictionary merged into it.
Windows::Foundation::IInspectable themed(ResourceDictionary const& dictionary, hstring const& theme,
                                         Windows::Foundation::IInspectable const& key) {
    if (const auto found = dictionary.ThemeDictionaries().TryLookup(box_value(theme)))
        if (const auto value = found.as<ResourceDictionary>().TryLookup(key)) return value;
    for (const auto& merged : dictionary.MergedDictionaries())
        if (const auto value = themed(merged, theme, key)) return value;
    return nullptr;
}

// The dark theme's surface brushes. WinUI's dictionary keeps one brush per key, which its controls' own keys alias, so
// recolouring these turns every surface that uses them black at once.
constexpr const wchar_t* kSurfaces[] = {
    L"ApplicationPageBackgroundThemeBrush",
    L"SolidBackgroundFillColorBaseBrush",
    L"SolidBackgroundFillColorBaseAltBrush",
    L"SolidBackgroundFillColorSecondaryBrush",
    L"SolidBackgroundFillColorTertiaryBrush",
    L"SolidBackgroundFillColorQuarternaryBrush",
    L"LayerFillColorDefaultBrush",
    L"CardBackgroundFillColorDefaultBrush",
    L"CardBackgroundFillColorSecondaryBrush",
};

// What stands above the page: menus, flyouts, drop-downs, tooltips and a dialog's content. On a black surface of their
// own they would merge into the page, their shadows unseen; a near-black one sets them apart.
constexpr const wchar_t* kRaised[] = {
    L"LayerFillColorAltBrush", // a dialog's content, above its buttons' base
    L"AcrylicBackgroundFillColorDefaultBrush",
    L"AcrylicBackgroundFillColorBaseBrush",
    L"AcrylicInAppFillColorDefaultBrush",
    L"AcrylicInAppFillColorBaseBrush",
    L"DesktopAcrylicTransparentBrush",
};

// The dark theme's strokes that darken what is under them, which black hides: they lighten it instead.
constexpr const wchar_t* kStrokes[] = {
    L"CardStrokeColorDefaultBrush",
    L"SurfaceStrokeColorFlyoutBrush",
};

// A brush as the dark theme had it: a solid brush's colour, an acrylic one's fallback.
struct Kept {
    Media::Brush brush;
    Windows::UI::Color color;
    bool alwaysFallback = false;
};

struct BlackSurfaces {
    bool shown = false;
    std::vector<Kept> kept;
};

BlackSurfaces& blackSurfaces() {
    static BlackSurfaces surfaces;
    return surfaces;
}

} // namespace

void showBlackSurfaces(bool black) {
    auto& surfaces = blackSurfaces();
    if (black == surfaces.shown) return;
    surfaces.shown = black;
    const Windows::UI::Color pureBlack = Microsoft::UI::Colors::Black();
    if (!black) {
        for (const auto& kept : surfaces.kept) {
            if (const auto solid = kept.brush.try_as<Media::SolidColorBrush>()) solid.Color(kept.color);
            if (const auto acrylic = kept.brush.try_as<Media::AcrylicBrush>()) {
                acrylic.FallbackColor(kept.color);
                acrylic.AlwaysUseFallback(kept.alwaysFallback);
            }
        }
        surfaces.kept.clear();
        return;
    }
    const auto resources = Application::Current().Resources();
    const auto recolour = [&](const wchar_t* key, Windows::UI::Color color) {
        const auto name = box_value(key);
        auto found = themed(resources, L"Dark", name);
        if (!found) found = themed(resources, L"Default", name);
        const auto brush = found.try_as<Media::Brush>();
        if (!brush || std::ranges::any_of(surfaces.kept, [&](const Kept& kept) { return kept.brush == brush; })) return;
        if (const auto solid = brush.try_as<Media::SolidColorBrush>()) {
            surfaces.kept.push_back({brush, solid.Color()});
            solid.Color(color);
        } else if (const auto acrylic = brush.try_as<Media::AcrylicBrush>()) {
            surfaces.kept.push_back({brush, acrylic.FallbackColor(), acrylic.AlwaysUseFallback()});
            acrylic.FallbackColor(color);
            acrylic.AlwaysUseFallback(true);
        }
    };
    for (const wchar_t* key : kSurfaces) recolour(key, pureBlack);
    for (const wchar_t* key : kRaised) recolour(key, Windows::UI::Color{0xFF, 0x1C, 0x1C, 0x1C});
    for (const wchar_t* key : kStrokes) recolour(key, Windows::UI::Color{0x29, 0xFF, 0xFF, 0xFF});
}

bool blackSurfacesShown() {
    return blackSurfaces().shown;
}

namespace {

using Windows::UI::ViewManagement::UIColorType;

constexpr UIColorType kShades[] = {UIColorType::AccentDark3, UIColorType::AccentDark2,  UIColorType::AccentDark1,
                                   UIColorType::Accent,      UIColorType::AccentLight1, UIColorType::AccentLight2,
                                   UIColorType::AccentLight3};

// WinUI's brushes painted with Windows' accent, which every control's own accent keys alias.
constexpr const wchar_t* kAccentBrushes[] = {
    L"AccentFillColorDefaultBrush",
    L"AccentFillColorSecondaryBrush",
    L"AccentFillColorTertiaryBrush",
    L"AccentFillColorSelectedTextBackgroundBrush",
    L"AccentTextFillColorPrimaryBrush",
    L"AccentTextFillColorSecondaryBrush",
    L"AccentTextFillColorTertiaryBrush",
    L"AccentAcrylicBackgroundFillColorBaseBrush",
    L"AccentAcrylicBackgroundFillColorDefaultBrush",
    L"AccentControlElevationBorderBrush",
    L"SystemControlHighlightAccentBrush",
    L"SystemControlBackgroundAccentBrush",
    L"SystemControlForegroundAccentBrush",
    L"SystemControlHighlightAltAccentBrush",
    L"SystemControlHighlightListAccentLowBrush",
    L"SystemControlHighlightListAccentMediumBrush",
    L"SystemControlHighlightListAccentHighBrush",
    L"SystemControlHighlightAltListAccentLowBrush",
    L"SystemControlHighlightAltListAccentMediumBrush",
    L"SystemControlHighlightAltListAccentHighBrush",
    L"SystemControlHyperlinkTextBrush",
};

// A brush, or a gradient's stop, that showed a shade of Windows' accent, by the shade's place in kShades.
struct Recoloured {
    Media::Brush brush;
    Media::GradientStop stop{nullptr};
    size_t shade = 0;
};

// A brush of the text on the accent, with the colour WinUI gave it.
struct TextOnAccent {
    Media::SolidColorBrush brush{nullptr};
    Windows::UI::Color original{};
    bool dark = false;
};

struct Accent {
    std::optional<Rgb> shown;
    std::vector<Recoloured> brushes;
    std::vector<TextOnAccent> text;
};

Accent& accent() {
    static Accent a;
    return a;
}

Windows::UI::Color colourOf(const Recoloured& r) {
    if (r.stop) return r.stop.Color();
    if (const auto solid = r.brush.try_as<Media::SolidColorBrush>()) return solid.Color();
    if (const auto acrylic = r.brush.try_as<Media::AcrylicBrush>()) return acrylic.TintColor();
    return {};
}

void paint(const Recoloured& r, Windows::UI::Color color) {
    color.A = colourOf(r).A;
    if (r.stop) {
        r.stop.Color(color);
    } else if (const auto solid = r.brush.try_as<Media::SolidColorBrush>()) {
        solid.Color(color);
    } else if (const auto acrylic = r.brush.try_as<Media::AcrylicBrush>()) {
        acrylic.TintColor(color);
        acrylic.FallbackColor(color);
    }
}

// The accent brushes of the light and dark themes not yet recoloured whose colour is one of Windows' shades.
void findAccentBrushes(Accent& a, const std::array<Windows::UI::Color, 7>& windows) {
    const auto resources = Application::Current().Resources();
    const auto add = [&](Recoloured r) {
        const auto color = colourOf(r);
        for (size_t i = 0; i < windows.size(); ++i)
            if (color.R == windows[i].R && color.G == windows[i].G && color.B == windows[i].B) {
                r.shade = i;
                a.brushes.push_back(r);
                return;
            }
    };
    for (const wchar_t* theme : {L"Light", L"Dark", L"Default"})
        for (const wchar_t* key : kAccentBrushes) {
            const auto brush = themed(resources, theme, box_value(key)).try_as<Media::Brush>();
            if (!brush || std::ranges::any_of(a.brushes, [&](const Recoloured& r) { return r.brush == brush; })) continue;
            if (const auto gradient = brush.try_as<Media::GradientBrush>())
                for (const auto& stop : gradient.GradientStops()) add({brush, stop});
            else
                add({brush});
        }
}

// The text brushes on the accent of the light and dark themes not yet kept.
void findTextOnAccent(Accent& a) {
    const auto resources = Application::Current().Resources();
    for (const bool dark : {false, true})
        for (const wchar_t* key : {L"TextOnAccentFillColorPrimaryBrush", L"TextOnAccentFillColorSecondaryBrush"}) {
            auto found = themed(resources, dark ? L"Dark" : L"Light", box_value(key));
            if (!found && dark) found = themed(resources, L"Default", box_value(key));
            const auto brush = found.try_as<Media::SolidColorBrush>();
            if (!brush || std::ranges::any_of(a.text, [&](const TextOnAccent& t) { return t.brush == brush; })) continue;
            a.text.push_back({brush, brush.Color(), dark});
        }
}

} // namespace

void showAccent(std::optional<Rgb> chosen) {
    auto& a = accent();
    std::array<Windows::UI::Color, 7> windows{};
    for (size_t i = 0; i < windows.size(); ++i) windows[i] = systemColors().GetColorValue(kShades[i]);
    // The brushes alone: a colour put in the Application's resources would keep WinUI from changing theme.
    if (!chosen || highContrast()) {
        for (const auto& r : a.brushes) paint(r, windows[r.shade]);
        a.brushes.clear();
        for (const auto& t : a.text) t.brush.Color(t.original);
        a.text.clear();
        a.shown.reset();
        return;
    }
    findAccentBrushes(a, windows);
    const auto shades = accentShades(*chosen);
    for (const auto& r : a.brushes) paint(r, {255, shades[r.shade].r, shades[r.shade].g, shades[r.shade].b});
    findTextOnAccent(a);
    for (const auto& t : a.text) {
        const auto text = textOnAccent(*chosen, t.dark);
        t.brush.Color({t.original.A, text.r, text.g, text.b});
    }
    a.shown = chosen;
}

Media::Brush themeBrush(ElementTheme theme, const wchar_t* key) {
    const auto resources = Application::Current().Resources();
    const auto name = box_value(key);
    // WinUI names the dark dictionary Default.
    const wchar_t* themes[2] = {L"Light", nullptr};
    if (highContrast())
        themes[0] = L"HighContrast";
    else if (theme == ElementTheme::Dark ||
             (theme == ElementTheme::Default && Application::Current().RequestedTheme() == ApplicationTheme::Dark)) {
        themes[0] = L"Dark";
        themes[1] = L"Default";
    }
    for (const wchar_t* dictionary : themes)
        if (dictionary)
            if (const auto value = themed(resources, dictionary, name)) return value.try_as<Media::Brush>();
    return resources.TryLookup(name).try_as<Media::Brush>();
}

Media::Brush themeBrush(FrameworkElement const& element, const wchar_t* key) {
    return themeBrush(element.ActualTheme(), key);
}

Media::Brush shapeBrush(ElementTheme theme, const wchar_t* key) {
    if (!highContrast()) return themeBrush(theme, key);
    using Windows::UI::ViewManagement::UIElementType;
    const std::wstring_view name(key);
    const auto type = name.starts_with(L"Accent")                         ? UIElementType::Highlight
                      : name.find(L"Disabled") != std::wstring_view::npos ? UIElementType::GrayText
                                                                          : UIElementType::WindowText;
    return Media::SolidColorBrush(systemColors().UIElementColor(type));
}

Media::Brush shapeBrush(FrameworkElement const& element, const wchar_t* key) {
    return shapeBrush(element.ActualTheme(), key);
}

Media::SolidColorBrush playedBrush(FrameworkElement const& element) {
    auto fill = shapeBrush(element, L"AccentFillColorDefaultBrush").as<Media::SolidColorBrush>();
    if (highContrast()) return fill;
    const auto rest = themeBrush(element, L"ControlStrongFillColorDefaultBrush").as<Media::SolidColorBrush>().Color();
    const auto page = themeBrush(element, L"SolidBackgroundFillColorBaseBrush").as<Media::SolidColorBrush>().Color();
    const auto over = [&](uint8_t front, uint8_t back) { return uint8_t((front * rest.A + back * (255 - rest.A)) / 255); };
    const auto windows = systemColors().GetColorValue(UIColorType::Accent);
    const Rgb chosen = accent().shown.value_or(Rgb{windows.R, windows.G, windows.B});
    const bool dark = element.ActualTheme() == ElementTheme::Dark;
    const auto played = playedBeside({over(rest.R, page.R), over(rest.G, page.G), over(rest.B, page.B)}, chosen, dark);
    if (played == accentShades(chosen)[dark ? 5 : 2]) return fill;
    return Media::SolidColorBrush(Windows::UI::Color{255, played.r, played.g, played.b});
}

void followTheme(FrameworkElement const& element, std::function<void()> paint) {
    // The colours' subscription lives as long as the element's own handler, which holds it.
    auto changed = std::make_shared<UISettings::ColorValuesChanged_revoker>(systemColors().ColorValuesChanged(
        auto_revoke, [queue = element.DispatcherQueue(), weak = make_weak(element), paint](auto&&, auto&&) {
            queue.TryEnqueue([weak, paint] {
                if (weak.get()) paint();
            });
        }));
    element.ActualThemeChanged([changed, paint = std::move(paint)](auto&&, auto&&) { paint(); });
}

void recolourAnimatedIcons(DependencyObject const& root) {
    std::vector<DependencyObject> pending{root};
    while (!pending.empty()) {
        const auto element = pending.back();
        pending.pop_back();
        const auto icon = element.try_as<Controls::AnimatedIcon>();
        const auto brush = icon ? icon.Foreground().try_as<Media::SolidColorBrush>() : nullptr;
        if (const auto source = brush ? icon.Source() : nullptr)
            source.SetColorProperty(L"Foreground", highContrast() ? systemColors().UIElementColor(
                                                                        Windows::UI::ViewManagement::UIElementType::WindowText)
                                                                  : brush.Color());
        for (int32_t child = 0; child < Media::VisualTreeHelper::GetChildrenCount(element); ++child)
            pending.push_back(Media::VisualTreeHelper::GetChild(element, child));
    }
}

} // namespace ui
