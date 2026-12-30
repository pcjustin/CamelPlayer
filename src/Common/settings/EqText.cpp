// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/settings/EqText.h"
#include "Common/platform/DecimalNumber.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <optional>
#include <sstream>

namespace camel {
namespace {

std::string upper(std::string_view text) {
    std::string out(text);
    for (auto& c : out) c = char(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

std::optional<double> number(std::string_view text) {
    // from_chars takes no leading "+", which presets write for a boost.
    if (text.size() > 1 && text.front() == '+' && text[1] != '-' && text[1] != '+') text.remove_prefix(1);
    double value = 0;
    const auto [end, error] = platform::decimalFromChars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return value;
}

std::optional<EqKind> kindOf(std::string_view code) {
    if (code == "PK" || code == "PEQ") return EqKind::Peaking;
    if (code == "LS" || code == "LSC") return EqKind::LowShelf;
    if (code == "HS" || code == "HSC") return EqKind::HighShelf;
    if (code == "LP" || code == "LPQ") return EqKind::LowPass;
    if (code == "HP" || code == "HPQ") return EqKind::HighPass;
    if (code == "BP") return EqKind::BandPass;
    if (code == "NO") return EqKind::Notch;
    if (code == "AP") return EqKind::AllPass;
    return std::nullopt;
}

const char* codeOf(EqKind kind) {
    switch (kind) {
    case EqKind::LowShelf:
        return "LSC";
    case EqKind::HighShelf:
        return "HSC";
    case EqKind::LowPass:
        return "LPQ";
    case EqKind::HighPass:
        return "HPQ";
    case EqKind::BandPass:
        return "BP";
    case EqKind::Notch:
        return "NO";
    case EqKind::AllPass:
        return "AP";
    default:
        return "PK";
    }
}

// The Q of each line `band` is written as. Equalizer APO has no pass filter steeper than 12 dB/oct, so a steeper
// Butterworth one is written as its second-order sections, without the first-order section of an odd order.
std::vector<double> sectionQs(const EqBand& band) {
    if ((band.kind != EqKind::LowPass && band.kind != EqKind::HighPass) || band.slope <= 12) return {band.q};
    const uint32_t order = band.slope / 6;
    std::vector<double> qs;
    for (uint32_t k = 1; k <= order / 2; ++k) {
        const double angle = order % 2 == 0 ? std::numbers::pi * (2 * k - 1) / (2 * order) : std::numbers::pi * k / order;
        qs.push_back(1 / (2 * std::cos(angle)));
    }
    return qs;
}

} // namespace

std::vector<EqBand> parseEqualizerApo(std::string_view text, EqImportNotes* notes) {
    std::vector<EqBand> bands;
    auto channels = EqChannels::All;
    std::istringstream lines{std::string(text)};
    int lineNumber = 0;
    for (std::string line; std::getline(lines, line);) {
        ++lineNumber;
        std::istringstream words(upper(line));
        std::vector<std::string> tokens;
        for (std::string word; words >> word;) tokens.push_back(word);
        if (tokens.empty()) continue;
        if (tokens[0] == "CHANNEL:" && tokens.size() >= 2) {
            const auto names = [&](std::string_view letter, std::string_view digit) {
                return std::any_of(tokens.begin() + 1, tokens.end(), [&](const auto& t) { return t == letter || t == digit; });
            };
            const bool left = names("L", "1"), right = names("R", "2");
            channels = left == right || names("ALL", "ALL") ? EqChannels::All : left ? EqChannels::Left : EqChannels::Right;
            continue;
        }
        if (!tokens[0].starts_with("FILTER")) continue;
        // "Filter 1: ON PK ..." or "Filter: ON PK ...": the state follows the token that ends with a colon.
        size_t at = 0;
        while (at < tokens.size() && !tokens[at].ends_with(':')) ++at;
        if (at + 2 >= tokens.size()) continue;
        const auto kind = kindOf(tokens[at + 2]);
        if (!kind) continue;
        EqBand band;
        band.kind = *kind;
        band.channels = channels;
        band.enabled = tokens[at + 1] == "ON";
        bool frequency = false;
        bool usable = true;
        bool held = false;
        const auto hold = [&](double value, double low, double high) {
            const double kept = std::clamp(value, low, high);
            held = held || kept != value;
            return kept;
        };
        for (size_t i = at + 3; i + 1 < tokens.size(); ++i) {
            const auto value = number(tokens[i + 1]);
            if (!value) continue;
            const bool known = tokens[i] == "FC" || tokens[i] == "GAIN" || tokens[i] == "Q";
            if (known && !std::isfinite(*value)) {
                usable = false;
            } else if (tokens[i] == "FC") {
                usable = usable && *value > 0;
                band.frequencyHz = hold(*value, EqBand::kMinFrequencyHz, EqBand::kMaxFrequencyHz);
                frequency = true;
            } else if (tokens[i] == "GAIN") {
                band.gainDb = hold(*value, EqBand::kMinGainDb, EqBand::kMaxGainDb);
            } else if (tokens[i] == "Q") {
                usable = usable && *value > 0;
                band.q = hold(*value, EqBand::kMinQ, EqBand::kMaxQ);
            }
        }
        if (!frequency || !usable) {
            if (notes) notes->dropped.push_back(lineNumber);
            continue;
        }
        if (held && notes) notes->held.push_back(lineNumber);
        bands.push_back(band);
    }
    return bands;
}

std::string formatEqualizerApo(const std::vector<EqBand>& bands, double preampDb) {
    std::string text;
    char line[160];
    // Rounded down, so the written preamp never leaves less headroom than the bands need.
    snprintf(line, sizeof line, "Preamp: %.1f dB\r\n", std::floor(preampDb * 10) / 10 + 0.0);
    text += line;
    auto channels = EqChannels::All;
    int index = 0;
    for (const auto& band : bands) {
        if (band.channels != channels) {
            channels = band.channels;
            text += channels == EqChannels::Left    ? "Channel: L\r\n"
                    : channels == EqChannels::Right ? "Channel: R\r\n"
                                                    : "Channel: ALL\r\n";
        }
        const bool gain = band.kind == EqKind::Peaking || band.kind == EqKind::LowShelf || band.kind == EqKind::HighShelf;
        for (const double q : sectionQs(band)) {
            int length = snprintf(line, sizeof line, "Filter %d: %s %s Fc %g Hz", ++index, band.enabled ? "ON" : "OFF",
                                  codeOf(band.kind), band.frequencyHz);
            if (gain) length += snprintf(line + length, sizeof line - size_t(length), " Gain %.1f dB", band.gainDb);
            snprintf(line + length, sizeof line - size_t(length), " Q %.2f\r\n", q);
            text += line;
        }
    }
    return text;
}

} // namespace camel
