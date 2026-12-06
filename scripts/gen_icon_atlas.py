"""Pack the project logo and the UI icons into src/icons.inc.

Every glyph is drawn here or in clay_icons.py; none comes from another
project. They are rasterized with transparent backgrounds so the outliner
can tint them over zebra rows.

The logo sits on a rounded black app-icon tile, with transparent space
outside the tile. The private build's mark is a faceted octagonal nut; the
public edition's is a cube carved toward a sphere, a blockout becoming a
form. EDITION picks one: the public export's rename changes it, and the
export reruns this script in its tree.
"""
from __future__ import annotations

import math
from io import BytesIO
import sys
from pathlib import Path

import cairosvg
import numpy as np
from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).resolve().parent))
import clay_icons  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
# Which mark to draw (see the docstring).
EDITION = "Formwright"
LOGO_PNG = ROOT / "resources" / "formwright_logo.png"
LOGO_ICO = ROOT / "resources" / "formwright_logo.ico"
EXPERIMENTAL_PNG = ROOT / "resources" / "formwright_logo_experimental.png"
EXPERIMENTAL_ICO = ROOT / "resources" / "formwright_logo_experimental.ico"
ATLAS_PNG = ROOT / "resources" / "icon_atlas.png"
OUT = ROOT / "src" / "icons.inc"

LOGO_ATLAS = 128
ICON_ATLAS = 96
ICON_SRC = 192
GAP = 8
GREY = (224, 224, 224, 255)

# The outliner's icons, on the Properties tabs' grid and line weight (see
# TAB_SVG below). Objects reuse their Data tab glyph; hidden states are the
# visible ones struck through (SLASHED).
OUTLINER_SVG = {
    # A box with its lid: a collection holds objects.
    "OUTLINER_COLLECTION":
        '<rect x="10" y="22" width="44" height="32" rx="4"/>'
        '<path d="M7 13H57V22H7Z"/><path d="M26 32H38"/>',
    "OUTLINER_OB_MESH":
        '<path d="M32 10 54 50H10Z"/>'
        '<g fill="#fff"><circle cx="32" cy="10" r="5"/><circle cx="54" cy="50" r="5"/>'
        '<circle cx="10" cy="50" r="5"/></g>',
    # Three axes from one point: an empty is only a transform.
    "OUTLINER_OB_EMPTY":
        '<path d="M32 34V8M32 34 10 47M32 34 54 47"/>',
    "OUTLINER_OB_LIGHT":
        '<path d="M24 41C17 36 15 30 15 25A17 17 0 0 1 49 25C49 30 47 36 40 41V46H24Z"/>'
        '<path d="M26 54H38"/>',
    "OUTLINER_OB_CAMERA":
        '<rect x="7" y="20" width="36" height="26" rx="5"/><path d="M43 29 57 21V45L43 37"/>',
    "HIDE_OFF":
        '<path d="M5 32C13 19 22 14 32 14S51 19 59 32C51 45 42 50 32 50S13 45 5 32Z"/>'
        '<circle cx="32" cy="32" r="8"/>',
    "RESTRICT_RENDER_OFF":
        '<rect x="8" y="20" width="48" height="33" rx="5"/><circle cx="32" cy="36" r="9"/>'
        '<path d="M22 20 26 11H38L42 20"/>',
}
ICONS = ["OUTLINER_COLLECTION", "OUTLINER_OB_MESH", "OUTLINER_OB_EMPTY",
         "OUTLINER_OB_LIGHT", "OUTLINER_OB_CAMERA", "HIDE_OFF", "HIDE_ON",
         "RESTRICT_RENDER_OFF", "RESTRICT_RENDER_ON"]

# The Properties tabs, drawn alike on one grid: the same line weight and the
# same optical size, so they read as a set. Never stretched to fit.
TAB_SVG = {
    "PROPERTIES_OBJECT":
        '<path d="M32 8 53 20V44L32 56 11 44V20Z"/><path d="M11 20 32 32 53 20M32 32V56"/>',
    "PROPERTIES_TOOL":
        '<path d="M45 10A13 13 0 0 0 28 27L10 45A6 6 0 0 0 19 54L37 36A13 13 0 0 0 54 19L45 28 36 19Z"/>',
    "PROPERTIES_MATERIAL":
        '<circle cx="32" cy="32" r="23"/>'
        '<path d="M32 9A23 23 0 0 0 32 55Z" fill="#fff" fill-opacity=".8" stroke="none"/>',
    "PROPERTIES_WORLD":
        '<circle cx="32" cy="32" r="23"/><ellipse cx="32" cy="32" rx="10" ry="23"/>'
        '<path d="M9 32H55"/>',
    "PROPERTIES_RENDER":
        '<rect x="8" y="20" width="48" height="33" rx="5"/><circle cx="32" cy="36" r="9"/>'
        '<path d="M22 20 26 11H38L42 20"/>',
    # The tabs that come and go: Data (by what the selection is), Bake and
    # Layers; and a layer folder. Same grid, same weight as the five above.
    "PROPERTIES_DATA_MESH":
        '<path d="M32 10 54 50H10Z"/>'
        '<g fill="#fff"><circle cx="32" cy="10" r="5"/><circle cx="54" cy="50" r="5"/>'
        '<circle cx="10" cy="50" r="5"/></g>',
    "PROPERTIES_DATA_LIGHT":
        '<path d="M24 41C17 36 15 30 15 25A17 17 0 0 1 49 25C49 30 47 36 40 41V46H24Z"/>'
        '<path d="M26 54H38"/>',
    "PROPERTIES_DATA_CAMERA":
        '<rect x="7" y="20" width="36" height="26" rx="5"/><path d="M43 29 57 21V45L43 37"/>',
    "PROPERTIES_BAKE":
        '<rect x="9" y="30" width="46" height="25" rx="5"/><path d="M9 42.5H55M32 30V55"/>'
        '<path d="M32 6V22M24 15 32 23 40 15"/>',
    "PROPERTIES_LAYERS":
        '<path d="M32 9 55 21 32 33 9 21Z"/><path d="M9 32 32 44 55 32"/>'
        '<path d="M9 43 32 55 55 43"/>',
    "PROPERTIES_FOLDER":
        '<path d="M8 18A4 4 0 0 1 12 14H25L30 20H52A4 4 0 0 1 56 24V48A4 4 0 0 1 52 52H12'
        'A4 4 0 0 1 8 48Z"/>',
}


def tab_icon(name: str, px: int) -> Image.Image:
    return svg_icon(TAB_SVG[name], px)


def svg_icon(body: str, px: int, weight: float = 4.5) -> Image.Image:
    svg = ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64" fill="none" '
           f'stroke="#fff" stroke-width="{weight}" stroke-linejoin="round" '
           f'stroke-linecap="round">{body}</svg>')
    png = cairosvg.svg2png(bytestring=svg.encode(), output_width=px, output_height=px)
    return Image.open(BytesIO(png)).convert("RGBA")


# Drawn glyphs. Identifiers must stay aligned with
# SculptBrushMode, SurfaceBrushMode, and the paint channel table.
DRAWN = [
    "BRUSH_ADD", "BRUSH_SUBTRACT", "BRUSH_SMOOTH", "BRUSH_FLATTEN",
    "BRUSH_INFLATE", "BRUSH_CREASE", "BRUSH_CLAY_ADD", "BRUSH_CLAY_STRIPS",
    "BRUSH_PINCH", "BRUSH_SCRAPE", "BRUSH_FILL", "BRUSH_DRAW", "BRUSH_GRAB",
    "BRUSH_SNAKE", "BRUSH_MASK", "BRUSH_POSE", "BRUSH_DRAW_SHARP",
    "BRUSH_LAYER", "BRUSH_SUBDIVIDE", "BRUSH_COLLAPSE", "PAINT_BASE_COLOR",
    "PAINT_ROUGHNESS", "PAINT_METALLIC", "PAINT_NORMAL", "PAINT_HEIGHT",
    "PAINT_EMISSIVE", "PAINT_SUBSURFACE", "BRUSH_FACE_SET", "BRUSH_NUDGE",
    "BRUSH_THUMB", "BRUSH_ROTATE", "BRUSH_ELASTIC", "BRUSH_RELAX",
    "BRUSH_MULTIPLANE", "BRUSH_CLAY_THUMB", "BRUSH_LAYER_HEIGHT",
    "PROPERTIES_OBJECT", "PROPERTIES_TOOL", "PROPERTIES_MATERIAL",
    "PROPERTIES_WORLD", "PROPERTIES_RENDER", "TOOL_BRUSH", "TOOL_STAMP", "TOOL_TUBE",
    "PROPERTIES_DATA_MESH", "PROPERTIES_DATA_LIGHT", "PROPERTIES_DATA_CAMERA",
    "PROPERTIES_BAKE", "PROPERTIES_LAYERS", "PROPERTIES_FOLDER",
]
VOXEL_BRUSHES = [
    "BRUSH_ADD", "BRUSH_SUBTRACT", "BRUSH_SMOOTH", "BRUSH_FLATTEN",
    "BRUSH_INFLATE", "BRUSH_CREASE", "BRUSH_CLAY_ADD", "BRUSH_CLAY_STRIPS",
    "BRUSH_PINCH", "BRUSH_SCRAPE", "BRUSH_FILL", "BRUSH_LAYER_HEIGHT",
]
SURFACE_BRUSHES = [
    "BRUSH_DRAW", "BRUSH_CLAY_ADD", "BRUSH_CLAY_STRIPS", "BRUSH_SMOOTH",
    "BRUSH_FLATTEN", "BRUSH_INFLATE", "BRUSH_CREASE", "BRUSH_GRAB",
    "BRUSH_SNAKE", "BRUSH_MASK", "BRUSH_POSE", "BRUSH_DRAW_SHARP",
    "BRUSH_PINCH", "BRUSH_SCRAPE", "BRUSH_FILL", "BRUSH_LAYER",
    "BRUSH_SUBDIVIDE", "BRUSH_COLLAPSE", "BRUSH_FACE_SET", "BRUSH_NUDGE",
    "BRUSH_THUMB", "BRUSH_ROTATE", "BRUSH_ELASTIC", "BRUSH_RELAX",
    "BRUSH_MULTIPLANE", "BRUSH_CLAY_THUMB", "BRUSH_LAYER_HEIGHT",
]
PAINT_CHANNELS = [
    "PAINT_BASE_COLOR", "PAINT_ROUGHNESS", "PAINT_METALLIC", "PAINT_NORMAL",
    "PAINT_HEIGHT", "PAINT_EMISSIVE", "PAINT_SUBSURFACE",
]


def app_tile_mask(size: int, content_scale: float = 0.90) -> Image.Image:
    # The black field is an app-icon tile, not the image canvas: a narrow
    # transparent gutter and broad rounded corners let the desktop show
    # through.
    scale = 4
    hi_size = size * scale
    mask = Image.new("L", (hi_size, hi_size), 0)
    tile_side = size * (1.0 - 2.0 * 0.035) * content_scale
    inset = (size - tile_side) * 0.5 * scale
    ImageDraw.Draw(mask).rounded_rectangle(
        (inset, inset, hi_size - inset, hi_size - inset),
        radius=size * 0.17 * content_scale * scale, fill=255)
    return mask.resize((size, size), Image.Resampling.LANCZOS)


def make_formwright_logo(size: int) -> Image.Image:
    """A cube intersected with a sphere, seen corner-on: three lit faces
    whose corners are rounded away. Ray-marched orthographically at 3x and
    reduced, so the hexagonal silhouette stays clean at 16 px."""
    ss = 3
    n = size * ss
    coords = (np.arange(n) + 0.5) / n * 2.0 - 1.0
    x, y = np.meshgrid(coords * 1.30, -coords * 1.30)
    yaw, pitch = math.radians(45.0), math.radians(-35.26)
    cy_, sy_, cp, sp = math.cos(yaw), math.sin(yaw), math.cos(pitch), math.sin(pitch)
    rotation = (np.array([[1, 0, 0], [0, cp, -sp], [0, sp, cp]]) @
                np.array([[cy_, 0, sy_], [0, 1, 0], [-sy_, 0, cy_]]))

    def sdf(p: np.ndarray) -> np.ndarray:
        q = p @ rotation  # world to object
        b = np.abs(q) - 0.50
        box = (np.linalg.norm(np.maximum(b, 0.0), axis=-1) +
               np.minimum(b.max(-1), 0.0))
        return np.maximum(box, np.linalg.norm(q, axis=-1) - 0.79)

    origin = np.stack([x, y, np.full_like(x, 3.0)], -1)
    t = np.zeros(x.shape)
    hit = np.zeros(x.shape, bool)
    for _ in range(90):
        d = sdf(origin + t[..., None] * np.array([0.0, 0.0, -1.0]))
        hit |= d < 1e-4
        t = np.where(hit, t, t + d * 0.9)
    p = origin + t[..., None] * np.array([0.0, 0.0, -1.0])
    e = 1e-3
    normal = np.stack([sdf(p + [e, 0, 0]) - sdf(p - [e, 0, 0]),
                       sdf(p + [0, e, 0]) - sdf(p - [0, e, 0]),
                       sdf(p + [0, 0, e]) - sdf(p - [0, 0, e])], -1)
    normal /= np.linalg.norm(normal, axis=-1, keepdims=True) + 1e-9
    # One soft upper-left studio light, as on the nut, and a faint rim. The
    # floor keeps the darkest face above make_experimental_logo's tile cut.
    light = np.array([-0.55, 0.62, 0.56])
    light /= np.linalg.norm(light)
    lambert = np.clip((normal * light).sum(-1), 0.0, 1.0)
    rim = np.clip(1.0 - normal[..., 2], 0.0, 1.0) ** 3
    value = np.clip(0.30 + 0.66 * lambert ** 1.2 + 0.08 * rim, 0.0, 0.94)
    alpha = hit.astype(float)
    rgba = np.stack([value * alpha] * 3 + [alpha], -1)
    rgba = rgba.reshape(size, ss, size, ss, 4).mean(axis=(1, 3))
    a = rgba[..., 3:4]
    rgb = np.where(a > 1e-4, rgba[..., :3] / np.maximum(a, 1e-4), 0.0)
    mark = Image.fromarray(
        (np.concatenate([rgb, a], -1) * 255.0).round().clip(0, 255)
        .astype(np.uint8), "RGBA")
    transparent = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    black_tile = Image.composite(
        Image.new("RGBA", (size, size), (0, 0, 0, 255)), transparent,
        app_tile_mask(size))
    return Image.alpha_composite(black_tile, mark)


def make_logo(size: int) -> Image.Image:
    if EDITION == "Formwright":
        return make_formwright_logo(size)
    return make_nut_logo(size)


def make_nut_logo(size: int) -> Image.Image:
    # Geometry is rasterised at 4x and reduced once. That keeps the tile's
    # rounded corners, the nut's crisp corners and the circular bore clean in
    # the 16 px Windows icon as well as in the 512 px source.
    scale = 4
    hi_size = size * scale
    cx = cy = size / 2.0
    margin = size * 0.14
    content_scale = 0.90
    width = (size - 2 * margin) * content_scale
    outer_radius = (width / 2.0) / math.cos(math.pi / 8.0)
    vertices = [
        (cx + outer_radius * math.cos(math.pi / 8.0 + i * math.pi / 4.0),
         cy + outer_radius * math.sin(math.pi / 8.0 + i * math.pi / 4.0))
        for i in range(8)
    ]

    ring_mask_hi = Image.new("L", (hi_size, hi_size), 0)
    mask_draw = ImageDraw.Draw(ring_mask_hi)
    mask_draw.polygon([(x * scale, y * scale) for x, y in vertices], fill=255)
    hole = width * 0.32
    mask_draw.ellipse(((cx - hole) * scale, (cy - hole) * scale,
                       (cx + hole) * scale, (cy + hole) * scale), fill=0)
    ring_mask = ring_mask_hi.resize((size, size), Image.Resampling.LANCZOS)

    # Cursor's dimensional mark gets its depth from restrained grayscale
    # facets rather than outlines. Keep that language, but wrap it around the
    # nut: eight directional faces under one soft upper-left studio light,
    # with narrow highlights at the machined inner and outer edges.
    facet_light = (18.0, 12.0, 2.0, -11.0, -18.0, -9.0, 5.0, 15.0)
    inner_radius = hole
    outer_edge = width * 0.50
    pixels: list[tuple[int, int, int, int]] = []
    for y in range(size):
        dy = (y + 0.5 - cy) / size
        for x in range(size):
            dx = (x + 0.5 - cx) / size
            angle = (math.atan2(dy, dx) + 2.0 * math.pi) % (2.0 * math.pi)
            sector = int((angle + math.pi / 8.0) / (math.pi / 4.0)) % 8
            distance = math.hypot(dx * size, dy * size)
            inner_highlight = 15.0 * math.exp(-max(0.0, distance - inner_radius) /
                                              max(1.0, size * 0.026))
            outer_shadow = 12.0 * max(0.0, min(1.0,
                                      (distance - outer_edge * 0.90) /
                                      max(1.0, outer_edge * 0.10)))
            studio_light = (-dx - dy) * 24.0
            value = round(190.0 + facet_light[sector] + studio_light +
                          inner_highlight - outer_shadow)
            value = max(92, min(238, value))
            pixels.append((value, value, value, 255))
    shading = Image.new("RGBA", (size, size))
    shading.putdata(pixels)

    # The black field is an app-icon tile, not the image canvas: a narrow
    # transparent gutter and broad rounded corners let the desktop show
    # through, as in Cursor's icon, while the nut itself stays geometric.
    tile_mask_hi = Image.new("L", (hi_size, hi_size), 0)
    tile_draw = ImageDraw.Draw(tile_mask_hi)
    original_tile_side = size * (1.0 - 2.0 * 0.035)
    tile_side = original_tile_side * content_scale
    tile_inset = (size - tile_side) * 0.5 * scale
    tile_draw.rounded_rectangle(
        (tile_inset, tile_inset, hi_size - tile_inset, hi_size - tile_inset),
        radius=size * 0.17 * content_scale * scale,
        fill=255,
    )
    tile_mask = tile_mask_hi.resize((size, size), Image.Resampling.LANCZOS)
    transparent = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    black_tile = Image.composite(
        Image.new("RGBA", (size, size), (0, 0, 0, 255)), transparent, tile_mask)
    return Image.composite(shading, black_tile, ring_mask)


def make_experimental_logo(logo: Image.Image) -> Image.Image:
    # Builds from main carry this instead: the same nut on a red tile, struck
    # through with a white X, so an experimental build is never mistaken for
    # the stable one in the taskbar, the Start menu or the splash.
    size = logo.width
    scale = 4
    red = Image.new("RGBA", logo.size, (200, 30, 30, 255))
    r, g, b, a = logo.split()
    # The black tile becomes red; the grey nut keeps its shading.
    lum = r.point(lambda v: 255 if v > 60 else 0)
    tile = Image.composite(logo, red, lum)
    tile.putalpha(a)
    lo, hi = size * 0.22, size * 0.78

    def x_mask(half_width: float) -> Image.Image:
        # Each bar is a rotated rectangle drawn as a polygon: PIL's wide
        # lines are not centred on their axis at a diagonal.
        mask = Image.new("L", (size * scale, size * scale), 0)
        draw = ImageDraw.Draw(mask)
        d = half_width / math.sqrt(2.0)
        for (x0, y0, x1, y1) in ((lo, lo, hi, hi), (lo, hi, hi, lo)):
            nx = -d if y1 > y0 else d
            pts = [(x0 + nx, y0 + d), (x1 + nx, y1 + d),
                   (x1 - nx, y1 - d), (x0 - nx, y0 - d)]
            draw.polygon([(x * scale, y * scale) for x, y in pts], fill=255)
        return mask.resize(logo.size, Image.Resampling.LANCZOS)

    outline = x_mask(size * 0.085)
    core_mask = x_mask(size * 0.055)
    dark = Image.new("RGBA", logo.size, (60, 0, 0, 255))
    white = Image.new("RGBA", logo.size, (255, 255, 255, 255))
    out = Image.composite(dark, tile, outline)
    out = Image.composite(white, out, core_mask)
    out.putalpha(a)
    return out


# Hidden states: the visible glyph, struck through.
SLASHED = {"HIDE_ON": "HIDE_OFF", "RESTRICT_RENDER_ON": "RESTRICT_RENDER_OFF"}


def slashed(glyph: Image.Image) -> Image.Image:
    """The glyph with a diagonal stroke across it and a clear gap either
    side of the stroke, so the two read apart at 16 px."""
    px = glyph.size[0]
    start, end = (px * 0.14, px * 0.14), (px * 0.86, px * 0.86)
    gap = Image.new("L", glyph.size, 255)
    ImageDraw.Draw(gap).line([start, end], fill=0, width=round(px * 0.22))
    out = glyph.copy()
    out.putalpha(Image.composite(out.getchannel("A"),
                                 Image.new("L", glyph.size, 0), gap))
    ImageDraw.Draw(out).line([start, end], fill=GREY, width=round(px * 0.09))
    return out


def _cell(px: int = ICON_SRC) -> tuple[Image.Image, ImageDraw.ImageDraw]:
    im = Image.new("RGBA", (px, px), (0, 0, 0, 0))
    return im, ImageDraw.Draw(im)


def draw_named_icon(name: str, px: int = ICON_SRC) -> Image.Image:
    im, d = _cell(px)
    m = px / 64.0
    g = GREY
    w = max(2, int(round(3 * m)))

    def L(*pts: tuple[float, float], width: int | None = None) -> None:
        d.line([(x * m, y * m) for x, y in pts], fill=g, width=width or w)

    def P(pts: list[tuple[float, float]]) -> None:
        d.polygon([(x * m, y * m) for x, y in pts], fill=g)

    def E(box: tuple[float, float, float, float], fill: bool = False) -> None:
        bb = (box[0] * m, box[1] * m, box[2] * m, box[3] * m)
        if fill:
            d.ellipse(bb, fill=g)
        else:
            d.ellipse(bb, outline=g, width=w)

    def R(box: tuple[float, float, float, float], fill: bool = False) -> None:
        bb = (box[0] * m, box[1] * m, box[2] * m, box[3] * m)
        if fill:
            d.rectangle(bb, fill=g)
        else:
            d.rectangle(bb, outline=g, width=w)

    return im


def fit_content(im: Image.Image, px: int, pad_frac: float = 0.10) -> Image.Image:
    bbox = im.split()[-1].getbbox() if im.mode == "RGBA" else im.getbbox()
    if not bbox:
        return Image.new("RGBA", (px, px), (0, 0, 0, 0))
    cropped = im.crop(bbox)
    cw, ch = cropped.size
    inner = max(1, int(px * (1.0 - 2.0 * pad_frac)))
    if cw >= ch:
        nw, nh = inner, max(1, int(round(inner * ch / cw)))
    else:
        nh, nw = inner, max(1, int(round(inner * cw / ch)))
    fitted = cropped.resize((nw, nh), Image.Resampling.LANCZOS)
    cell = Image.new("RGBA", (px, px), (0, 0, 0, 0))
    cell.paste(fitted, ((px - nw) // 2, (px - nh) // 2), fitted)
    return cell


def write_inc(atlas: Image.Image, rects: list[tuple[str, int, int, int, int]]) -> None:
    pixels = atlas.tobytes()
    w, h = atlas.size
    # As in gen_font_atlas.py: the layout goes in a header every viewport
    # source includes, the pixels in the one file that compiles them
    # (src/viewport_assets.cpp).
    layout = [
        "// Generated by scripts/gen_icon_atlas.py.",
        f"constexpr int kIconAtlasW = {w};",
        f"constexpr int kIconAtlasH = {h};",
        "struct IconRect { int x, y, w, h; };",
    ]
    for name, x, y, iw, ih in rects:
        layout.append(f"constexpr IconRect kIcon_{name}{{{x}, {y}, {iw}, {ih}}};")
    def emit_array(ident: str, names: list[str]) -> None:
        layout.append(f"constexpr IconRect {ident}[] = {{")
        layout.append("  " + ", ".join(f"kIcon_{n}" for n in names) + ",")
        layout.append("};")
        layout.append(f"constexpr int {ident}Count = {len(names)};")
    emit_array("kIconVoxelBrush", VOXEL_BRUSHES)
    emit_array("kIconSurfaceBrush", SURFACE_BRUSHES)
    emit_array("kIconPaintChannel", PAINT_CHANNELS)
    # The pixels are embedded as a PNG and decoded once at start-up
    # (icon_atlas_pixels in src/viewport_assets.cpp): 2.8 MB of raw RGBA as
    # a C array was 9.6 MB of source the compiler had to read token by
    # token. PNG is lossless, so the decoded pixels are the atlas exactly.
    buffer = BytesIO()
    atlas.save(buffer, format="PNG", optimize=True)
    png = buffer.getvalue()
    assert Image.open(BytesIO(png)).convert("RGBA").tobytes() == pixels
    lines = [layout[0]]
    lines.append(f"const unsigned char kIconAtlasPng[{len(png)}] = {{")
    for i in range(0, len(png), 16):
        chunk = png[i : i + 16]
        lines.append("  " + ", ".join(str(b) for b in chunk) + ",")
    lines.append("};")
    OUT.write_text("\n".join(lines) + "\n", encoding="utf-8")
    OUT.with_name("icons_layout.inc").write_text("\n".join(layout) + "\n", encoding="utf-8")


def main() -> None:
    logo_hi = make_logo(512)
    logo_hi.save(LOGO_PNG)
    logo_hi.save(
        LOGO_ICO,
        sizes=[(16, 16), (32, 32), (48, 48), (64, 64), (256, 256)],
    )
    logo64 = logo_hi.resize((LOGO_ATLAS, LOGO_ATLAS), Image.Resampling.LANCZOS)
    experimental_hi = make_experimental_logo(logo_hi)
    experimental_hi.save(EXPERIMENTAL_PNG)
    experimental_hi.save(
        EXPERIMENTAL_ICO,
        sizes=[(16, 16), (32, 32), (48, 48), (64, 64), (256, 256)],
    )
    experimental64 = experimental_hi.resize((LOGO_ATLAS, LOGO_ATLAS),
                                            Image.Resampling.LANCZOS)

    glyphs: list[tuple[str, Image.Image]] = []
    shown: dict[str, Image.Image] = {}
    for ident in ICONS:
        if ident in SLASHED:
            hi = slashed(shown[SLASHED[ident]])
        else:
            # A heavier line than the tabs': the outliner draws these at
            # 16 px, beside text, and thin strokes read as greyed out.
            hi = fit_content(svg_icon(OUTLINER_SVG[ident], ICON_SRC, 6.5),
                             ICON_SRC)
            shown[ident] = hi
        glyph = hi.resize((ICON_ATLAS, ICON_ATLAS), Image.Resampling.LANCZOS)
        glyphs.append((ident, glyph))
    for ident in DRAWN:
        if ident in TAB_SVG:
            hi = tab_icon(ident, ICON_SRC)
        elif ident.startswith(("BRUSH_", "TOOL_")):
            hi = clay_icons.clay_icon(ident).resize((ICON_SRC, ICON_SRC))
        elif ident.startswith("PAINT_"):
            hi = clay_icons.paint_icon(ident).resize((ICON_SRC, ICON_SRC))
        else:
            hi = draw_named_icon(ident, ICON_SRC)
            hi = fit_content(hi, ICON_SRC, pad_frac=0.08)
        glyph = hi.resize((ICON_ATLAS, ICON_ATLAS), Image.Resampling.LANCZOS)
        glyphs.append((ident, glyph))

    cols = 12
    rows = (len(glyphs) + cols - 1) // cols
    atlas_w = max(GAP + 2 * (LOGO_ATLAS + GAP),
                  GAP + cols * (ICON_ATLAS + GAP))
    atlas_h = GAP + LOGO_ATLAS + GAP + rows * (ICON_ATLAS + GAP)
    atlas = Image.new("RGBA", (atlas_w, atlas_h), (0, 0, 0, 0))
    rects: list[tuple[str, int, int, int, int]] = []

    lx, ly = GAP, GAP
    atlas.paste(logo64, (lx, ly))
    rects.append(("LOGO", lx, ly, LOGO_ATLAS, LOGO_ATLAS))
    ex = lx + LOGO_ATLAS + GAP
    atlas.paste(experimental64, (ex, ly))
    rects.append(("LOGO_EXPERIMENTAL", ex, ly, LOGO_ATLAS, LOGO_ATLAS))

    iy0 = GAP + LOGO_ATLAS + GAP
    for i, (ident, glyph) in enumerate(glyphs):
        ix = GAP + (i % cols) * (ICON_ATLAS + GAP)
        iy = iy0 + (i // cols) * (ICON_ATLAS + GAP)
        atlas.paste(glyph, (ix, iy), glyph)
        rects.append((ident, ix, iy, ICON_ATLAS, ICON_ATLAS))

    atlas.save(ATLAS_PNG)
    write_inc(atlas, rects)
    print(f"wrote {OUT} {ATLAS_PNG} {LOGO_PNG} {LOGO_ICO}  atlas {atlas_w}x{atlas_h}")


if __name__ == "__main__":
    main()
