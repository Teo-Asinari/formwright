#!/usr/bin/env python3
"""Make a theme.json the viewport's built-in look.

    python3 scripts/bake_theme.py PATH/TO/theme.json

Rewrites the defaults in src/viewport_theme.hpp (every key the file sets)
and the matching palette constants in src/viewport_common.hpp, which the
app shows before the theme is first applied. Keys the file leaves out keep
their current defaults. Run clang-format afterwards.
"""
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
THEME_HPP = ROOT / "src" / "viewport_theme.hpp"
COMMON_HPP = ROOT / "src" / "viewport_common.hpp"

# JSON group -> the struct holding it in Theme.
STRUCTS = {
    "loading": "Loading", "interface": "Interface",
    "viewport": "ViewportLook", "readout": "Readout", "palette": "Palette",
    "atlas": "Atlas", "outline": "Outline", "islands": "Islands",
    "dialog": "Dialog",
}
# Groups whose struct lives in viewport_common.hpp instead.
COMMON_STRUCTS = {"glass": "GlassLook"}
# The palette constants mirrored in viewport_common.hpp.
CONSTANTS = {
    "kCanvas": ("interface", "canvas"), "kSurface": ("interface", "surface"),
    "kElevated": ("interface", "elevated"),
    "kHighlight": ("interface", "highlight"), "kZebra": ("interface", "zebra"),
    "kBorder": ("interface", "border"), "kFg": ("interface", "text"),
    "kFgSecondary": ("interface", "text_secondary"),
    "kMuted": ("interface", "muted"), "kAccent": ("interface", "accent"),
    "kDanger": ("interface", "danger"), "kSuccess": ("interface", "success"),
    "kSelection": ("interface", "selection"),
    "kOverlayInk": ("viewport", "overlay_ink"),
    "kGridMinor": ("viewport", "grid_minor"),
    "kGridMajor": ("viewport", "grid_major"),
    "kAxisX": ("viewport", "axis_x"), "kAxisY": ("viewport", "axis_y"),
    "kAxisZ": ("viewport", "axis_z"),
    "kSelectionOutline": ("outline", "colour"),
}
FLOATS = {
    "kCornerScale": ("interface", "corner_scale"),
    "kPanelDim": ("interface", "panel_dim"),
    "kPanelOpacity": ("interface", "panel_opacity"),
    "kGridLinePixels": ("viewport", "grid_spacing"),
}


def rgb8(text):
    return "rgb8(%d, %d, %d)" % tuple(int(text[i:i + 2], 16) for i in (1, 3, 5))


def number(value):
    text = "%g" % round(float(value), 3)
    return (text if "." in text or "e" in text else text + ".") + "F"


def literal(value):
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, str):
        return rgb8(value)
    return number(value)


def bake_struct(source, struct, values):
    start = source.index("struct %s {" % struct)
    ends = [i for i in (source.find("\n    } ", start),
                        source.find("\n};", start)) if i >= 0]
    end = min(ends)
    body = source[start:end]
    for key, value in values.items():
        pattern = re.compile(r"(\b%s\{)(rgb8\([^)]*\)|[^{}]*)(\})" %
                             re.escape(key))
        if len(pattern.findall(body)) != 1:
            sys.exit("cannot place %s.%s in Theme" % (struct, key))
        body = pattern.sub(lambda m: m.group(1) + literal(value) + m.group(3),
                           body)
    return source[:start] + body + source[end:]


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    theme = json.loads(Path(sys.argv[1]).read_text())
    source = THEME_HPP.read_text()
    common = COMMON_HPP.read_text()
    for group, values in theme.items():
        if group in COMMON_STRUCTS:
            common = bake_struct(common, COMMON_STRUCTS[group], values)
        elif group in STRUCTS:
            source = bake_struct(source, STRUCTS[group], values)
        else:
            sys.exit("unknown group " + group)
    THEME_HPP.write_text(source)
    for name, (group, key) in CONSTANTS.items():
        if key not in theme.get(group, {}):
            continue
        common, count = re.subn(
            r"((?:inline Rgb|constexpr auto) %s = )rgb8\([^)]*\)" % name,
            lambda m: m.group(1) + rgb8(theme[group][key]), common)
        if count != 1:
            sys.exit("cannot place " + name)
    for name, (group, key) in FLOATS.items():
        if key not in theme.get(group, {}):
            continue
        common, count = re.subn(
            r"(inline float %s = )[^;]*" % name,
            lambda m: m.group(1) + number(theme[group][key]), common)
        if count != 1:
            sys.exit("cannot place " + name)
    COMMON_HPP.write_text(common)
    print("baked", sys.argv[1])


main()
