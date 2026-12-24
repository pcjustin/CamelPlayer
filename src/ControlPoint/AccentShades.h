// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// An accent colour of one's own (Settings › Interface): the colour as "#RRGGBB" in the settings, and the lighter and
// darker shades WinUI takes from an accent, worked out from it as Windows works out its own.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace ui {

struct Rgb {
    uint8_t r = 0, g = 0, b = 0;
    bool operator==(const Rgb&) const = default;
};

inline std::optional<Rgb> parseAccent(std::string_view text) {
    if (text.size() != 7 || text[0] != '#') return std::nullopt;
    unsigned value = 0;
    for (const char c : text.substr(1)) {
        const int digit = c >= '0' && c <= '9'   ? c - '0'
                          : c >= 'a' && c <= 'f' ? c - 'a' + 10
                          : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                 : -1;
        if (digit < 0) return std::nullopt;
        value = value * 16 + unsigned(digit);
    }
    return Rgb{uint8_t(value >> 16), uint8_t(value >> 8), uint8_t(value)};
}

inline std::string accentText(Rgb c) {
    char text[8];
    std::snprintf(text, sizeof text, "#%02X%02X%02X", unsigned(c.r), unsigned(c.g), unsigned(c.b));
    return text;
}

// Dark3, Dark2, Dark1, the accent, Light1, Light2, Light3: each lighter shade a share of the way from the accent to
// white in HSL lightness, each darker one the same share towards black, hue and saturation kept. The shares are those
// of Windows' own shades of its accent (#298ECC gives #59C0FF, #80CEFF, #B3E2FF and #005F99, #004773, #002F4D), so a
// white accent stays white where WinUI uses a lighter shade, as the user chose it.
inline std::array<Rgb, 7> accentShades(Rgb accent) {
    const double r = accent.r / 255.0, g = accent.g / 255.0, b = accent.b / 255.0;
    const double high = std::max({r, g, b}), low = std::min({r, g, b});
    const double lightness = (high + low) / 2;
    const double chroma = high - low;
    double hue = 0;
    if (chroma > 0) {
        if (high == r)
            hue = std::fmod((g - b) / chroma, 6.0);
        else if (high == g)
            hue = (b - r) / chroma + 2;
        else
            hue = (r - g) / chroma + 4;
        if (hue < 0) hue += 6;
    }
    const double saturation = chroma > 0 ? chroma / (1 - std::abs(2 * lightness - 1)) : 0;
    const auto at = [&](double l) {
        const double c = (1 - std::abs(2 * l - 1)) * saturation;
        const double x = c * (1 - std::abs(std::fmod(hue, 2.0) - 1));
        const double m = l - c / 2;
        double rr = 0, gg = 0, bb = 0;
        switch (int(hue)) {
        case 0:
            rr = c, gg = x;
            break;
        case 1:
            rr = x, gg = c;
            break;
        case 2:
            gg = c, bb = x;
            break;
        case 3:
            gg = x, bb = c;
            break;
        case 4:
            rr = x, bb = c;
            break;
        default:
            rr = c, bb = x;
            break;
        }
        const auto channel = [](double v) { return uint8_t(std::lround(std::clamp(v, 0.0, 1.0) * 255)); };
        return Rgb{channel(rr + m), channel(gg + m), channel(bb + m)};
    };
    constexpr double kShares[] = {0.375, 0.52, 0.69};
    std::array<Rgb, 7> shades{};
    shades[3] = accent;
    for (size_t i = 0; i < 3; ++i) {
        shades[2 - i] = at(lightness * (1 - kShares[i]));
        shades[4 + i] = at(lightness + (1 - lightness) * kShares[i]);
    }
    return shades;
}

// The text on a control filled with the accent, its Dark1 shade in the light theme and its Light2 in the dark theme:
// WinUI's own, white in the light theme and black in the dark one, while it reads at WCAG's 4.5:1 against that fill, else
// the other, which then does. The accent itself is left as chosen.
inline Rgb textOnAccent(Rgb accent, bool dark) {
    const auto luminance = [](Rgb c) {
        const auto channel = [](uint8_t v) {
            const double x = v / 255.0;
            return x <= 0.03928 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * channel(c.r) + 0.7152 * channel(c.g) + 0.0722 * channel(c.b);
    };
    const double fill = luminance(accentShades(accent)[dark ? 5 : 2]);
    const Rgb black{0, 0, 0}, white{255, 255, 255};
    const bool winuiReads = dark ? (fill + 0.05) / 0.05 >= 4.5 : 1.05 / (fill + 0.05) >= 4.5;
    return dark == winuiReads ? black : white;
}

// The played part of the position bar beside the rest of it: the shade WinUI fills with, or where that is nearly the
// rest's own grey (a white accent in the light theme), the first shade further from the page that is not.
inline Rgb playedBeside(Rgb rest, Rgb accent, bool dark) {
    const auto shades = accentShades(accent);
    for (std::ptrdiff_t i = dark ? 5 : 2; i >= 0 && i < std::ssize(shades); i += dark ? 1 : -1) {
        const Rgb c = shades[size_t(i)];
        if (std::max({std::abs(c.r - rest.r), std::abs(c.g - rest.g), std::abs(c.b - rest.b)}) >= 32) return c;
    }
    return dark ? Rgb{255, 255, 255} : Rgb{0, 0, 0};
}

} // namespace ui
