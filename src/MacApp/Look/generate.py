# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

"""Turns the Windows app's look into the Mac's: python3 generate.py <repository> <output folder>

Tokens.swift: WinUI's brushes and type ramp (third_party/winui), the window's own brushes, the sizes of its styles and
named elements (src/ControlPoint/*.xaml), and the icons (icons.txt). <language>.lproj: the texts of the .resw files, with
the Mac's own words (<language>.strings) in place of those that speak of Windows.
"""

import pathlib
import re
import sys
import xml.etree.ElementTree as ET

X = "{http://schemas.microsoft.com/winfx/2006/xaml}"
root, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
window = sorted((root / "src/ControlPoint").glob("*.xaml"))
winui = root / "third_party/winui"
SHADES = ["Dark3", "Dark2", "Dark1", "", "Light1", "Light2", "Light3"]
NAMED = {"Transparent": 0x00FFFFFF, "Black": 0xFF000000, "White": 0xFFFFFFFF}


def local(element):
    return element.tag.rsplit("}", 1)[-1]


def camel(name):
    return name[0].lower() + name[1:]


def swift_name(name):
    return f"`{name}`" if name in ("repeat", "default", "in", "is", "as") else name


def argb(text):
    if text in NAMED:
        return NAMED[text]
    digits = text.lstrip("#")
    return int(digits if len(digits) == 8 else "FF" + digits, 16)


def number(value):
    return f"{float(value):g}"


# Brushes: theme dictionary -> brush -> Swift expression of its paint
def brushes(path):
    found = {}
    for theme in ET.parse(path).iter():
        if local(theme) != "ResourceDictionary" or theme.get(X + "Key") not in ("Default", "Light"):
            continue
        colors = {c.get(X + "Key"): argb(c.text.strip()) for c in theme if local(c) == "Color"}
        paints = found.setdefault(theme.get(X + "Key"), {})
        for brush in theme:
            if local(brush) != "SolidColorBrush":
                continue
            color, opacity = brush.get("Color"), float(brush.get("Opacity", 1))
            reference = re.fullmatch(r"\{(?:Static|Theme)Resource (\w+)\}", color)
            if reference and reference[1].startswith("SystemAccentColor"):
                shade = SHADES.index(reference[1].removeprefix("SystemAccentColor"))
                paint = f".accent({shade}, {number(opacity)})"
            else:
                if reference and reference[1] not in colors:
                    continue
                value = colors[reference[1]] if reference else argb(color)
                alpha = round((value >> 24) * opacity)
                paint = f".fixed(0x{alpha << 24 | value & 0xFFFFFF:08X})"
            paints[brush.get(X + "Key")] = paint
    return found


def black_surfaces():
    source = (root / "src/ControlPoint/ThemeBrush.cpp").read_text(encoding="utf-8-sig")
    loops = re.findall(r"for \(const wchar_t\* key : (\w+)\) recolour\(key, (.+)\);", source)
    assert len(loops) == 3, "ThemeBrush.cpp no longer lists the black theme's brushes as it did"
    black = {}
    for name, color in loops:
        keys = re.search(name + r"\[\] = \{(.*?)\n\};", source, re.S)[1]
        parts = re.findall(r"0x([0-9A-F]{2})", color)
        value = int("".join(parts), 16) if parts else 0xFF000000
        black |= {key: f".fixed(0x{value:08X})" for key in re.findall(r'L"(\w+)"', keys)}
    return black


def paints():
    common = brushes(winui / "Common_themeresources_any.xaml")
    black, lines, known = black_surfaces(), [], {}
    for key, dark in common["Default"].items():
        known[key] = (common["Light"][key], dark, black.get(key, dark))
    for path in window:
        for key, dark in brushes(path).get("Default", {}).items():
            if key.startswith("NowPlaying"):
                known[key] = (dark, dark, dark)
    for key, (light, dark, night) in sorted(known.items()):
        lines.append(f"    static let {camel(key.removesuffix('Brush'))} = Paint(light: {light}, dark: {dark}, black: {night})")
    return lines


# Styles and named elements
SIZES = ("Width", "Height", "MinWidth", "MinHeight", "MaxWidth", "MaxHeight", "Spacing", "RowSpacing", "ColumnSpacing",
         "FontSize", "Opacity", "OpenPaneLength")
INSETS = ("Padding", "Margin", "BorderThickness")


def constant(name, value):
    if not re.fullmatch(r"-?[\d.]+( *, *-?[\d.]+)*", value or ""):
        return None
    parts = [number(part) for part in value.split(",")]
    if name in SIZES or (name == "CornerRadius" and len(parts) == 1):
        return f"static let {camel(name)}: CGFloat = {parts[0]}"
    if name in INSETS:
        left, top, right, bottom = {1: parts * 4, 2: parts * 2, 4: parts}[len(parts)]
        return f"static let {camel(name)} = EdgeInsets(top: {top}, leading: {left}, bottom: {bottom}, trailing: {right})"
    if name == "CornerRadius":
        a, b, c, d = parts
        return (f"static let cornerRadius = RectangleCornerRadii(topLeading: {a}, bottomLeading: {d}, "
                f"bottomTrailing: {c}, topTrailing: {b})")
    return None


def metrics():
    lines = []
    for path in window:
        sized = {}
        for element in ET.parse(path).iter():
            if local(element) == "Style":
                name = element.get(X + "Key")
                values = {s.get("Property"): s.get("Value") for s in element if local(s) == "Setter"}
            else:
                name, values = element.get(X + "Name"), element.attrib
            constants = [c for key, value in values.items() if (c := constant(key, value))]
            if name and constants:
                assert sized.get(name, constants) == constants, f"{path.name} gives {name} two sets of sizes"
                sized[name] = constants
        if sized:
            lines.append(f"enum {path.stem}Size {{")
            for name, constants in sized.items():
                lines += [f"    enum {name} {{"] + [f"        {c}" for c in constants] + ["    }"]
            lines += ["}", ""]
    return lines


def type_ramp():
    document = ET.parse(winui / "TextBlock_themeresources.xaml").getroot()
    sizes = {d.get(X + "Key"): d.text for d in document if local(d) == "Double"}
    styles, lines = {}, []
    for style in document:
        if local(style) != "Style":
            continue
        name = style.get(X + "Key")
        base = re.search(r"StaticResource (\w+)", style.get("BasedOn", ""))
        values = dict(styles[base[1]]) if base else {}
        values |= {s.get("Property"): s.get("Value") for s in style}
        styles[name] = values
        if base:
            size = sizes[re.search(r"StaticResource (\w+)", values["FontSize"])[1]]
            weight = {"Normal": "regular", "SemiBold": "semibold"}[values["FontWeight"]]
            lines.append(f"    static let {camel(name.removesuffix('TextBlockStyle'))} = "
                         f"TextStyle(size: {number(size)}, weight: .{weight})")
    return lines


def icons():
    table = [line.split() for line in (root / "src/MacApp/Look/icons.txt").read_text().splitlines()
             if line and not line.startswith("#")]
    codes, symbols = {row[0] for row in table}, {row[4] for row in table if row[4] != "-"}
    for path in [*window, *sorted((root / "src/ControlPoint").glob("*.cpp")), *sorted((root / "src/ControlPoint").glob("*.h"))]:
        source = path.read_text(encoding="utf-8-sig")
        used = set(re.findall(r"(?:&#x|\\x)([EF][0-9A-F]{3})\b", source, re.I))
        missing = {code.upper() for code in used} - codes
        names = re.findall(r'(?<![\w.])(?:Icon|Symbol)="(\w+)"|\bSymbol::(\w+)', source)
        missing |= {a or b for a, b in names} - symbols
        assert not missing, f"{path.name} uses icons that icons.txt does not list: {', '.join(sorted(missing))}"
    lines = {}
    for segoe, name, font, code, _ in table:
        swift = re.sub(r"_(\w)", lambda m: m[1].upper(), name) + ("Filled" if font == "Filled" else "")
        lines.setdefault(swift, [font, name, code, []])[3].append(segoe)
    every = ", ".join(swift_name(swift) for swift in lines)
    return [f"    static let all = [{every}]"] + [f'    /// Segoe {", ".join(segoe)}\n    static let {swift_name(swift)} = '
            f'Icon(character: "\\u{{{code}}}", font: .{font.lower()}, name: "{name}")'
            for swift, (font, name, code, segoe) in lines.items()]


def corners():
    found = {e.get(X + "Key"): e.text for e in ET.parse(winui / "CornerRadius_themeresources.xaml").iter()
             if local(e) == "CornerRadius"}
    return [f"    static let {camel(key.removesuffix('CornerRadius'))}: CGFloat = {number(value.split(',')[0])}"
            for key, value in found.items()]


def texts(language, folder):
    quoted = lambda s: '"' + s.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n") + '"'
    data = ET.parse(root / f"src/ControlPoint/Strings/{language}/Resources.resw").getroot().iter("data")
    words = {quoted(d.get("name")): quoted(d.findtext("value")) for d in data}
    own = dict(re.findall(r'^("[^"]+") = (".*");$', (root / f"src/MacApp/Look/{language}.strings").read_text("utf-8"), re.M))
    unknown = [key for key in own if key not in words and not key.startswith('"Mac_')]
    assert not unknown, f"{language}.strings replaces texts Windows does not have: {', '.join(unknown)}"
    lines = [f"{key} = {value};" for key, value in (words | own).items()]
    (out / folder).mkdir(parents=True, exist_ok=True)
    (out / folder / "Localizable.strings").write_text("\n".join(lines) + "\n", encoding="utf-8")


out.mkdir(parents=True, exist_ok=True)
texts("en-US", "en.lproj")
texts("zh-TW", "zh-Hant.lproj")
swift = ["// Generated from the Windows app by src/MacApp/Look/generate.py.", "", "import SwiftUI", "", "extension Paint {", *paints(), "}", "",
         "extension TextStyle {", *type_ramp(), "}", "",
         "enum Corner {", *corners(), "}", "",
         "extension Icon {", *icons(), "}", "", *metrics()]
(out / "Tokens.swift").write_text("\n".join(swift), encoding="utf-8")
