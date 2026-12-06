"""Brush and paint channel icons that show what the tool does: a small lit
clay tile after the brush has passed over it, as sculpting apps draw their
brush thumbnails, in greyscale, with an arrow where the motion is the point. Paint channels
are spheres showing that channel. Used by gen_icon_atlas.py."""
from __future__ import annotations

import numpy as np
from PIL import Image, ImageDraw

SIZE = 192
SS = 2  # supersampled, for clean edges at the small sizes the UI draws
CLAY = np.array([0.70, 0.70, 0.70])
LIGHT = np.array([-0.5, -0.62, 0.6])
LIGHT = LIGHT / np.linalg.norm(LIGHT)


def grid(n: int = SIZE * SS) -> tuple[np.ndarray, np.ndarray]:
    a = (np.arange(n) + 0.5) / n * 2.0 - 1.0
    x, y = np.meshgrid(a, a)
    return x, y


def smooth(lo: float, hi: float, v: np.ndarray) -> np.ndarray:
    t = np.clip((v - lo) / (hi - lo), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def stroke_distance(x: np.ndarray, y: np.ndarray, amp: float = 0.22) -> np.ndarray:
    """Distance to a stroke that swings across the tile."""
    return y - amp * np.sin(x * 2.6)


def lumps(x: np.ndarray, y: np.ndarray) -> np.ndarray:
    return (np.sin(x * 11.0 + 1.3) * np.cos(y * 9.0 - 0.7)
            + 0.6 * np.sin((x + y) * 17.0)) * 0.5


def dome(x: np.ndarray, y: np.ndarray, r: float = 0.85) -> np.ndarray:
    return np.sqrt(np.clip(r * r - x * x - y * y, 0.0, None))


def blob(x, y, cx, cy, r):
    return np.exp(-((x - cx) ** 2 + (y - cy) ** 2) / (r * r))


def height(name: str, x: np.ndarray, y: np.ndarray) -> np.ndarray:
    d = stroke_distance(x, y)
    if name == "BRUSH_ADD" or name == "BRUSH_DRAW" or name == "TOOL_BRUSH":
        return 0.55 * np.exp(-((d / 0.26) ** 2))
    if name == "BRUSH_SUBTRACT":
        return -0.55 * np.exp(-((d / 0.26) ** 2))
    if name == "BRUSH_SMOOTH":
        return 0.09 * lumps(x, y) * smooth(0.25, -0.25, x + y * 0.3) + \
            0.15 * blob(x, y, 0.0, 0.0, 0.9)
    if name == "BRUSH_FLATTEN":
        return np.minimum(0.75 * dome(x, y), 0.32)
    if name == "BRUSH_INFLATE":
        return 0.95 * dome(x, y, 0.72)
    if name == "BRUSH_CREASE":
        return 0.18 * np.exp(-((d / 0.5) ** 2)) - 0.62 * np.exp(-np.abs(d) / 0.07)
    if name == "BRUSH_CLAY_ADD":
        return 0.28 * smooth(0.72, 0.62, np.hypot(x, y)) + 0.015 * lumps(x, y)
    if name == "BRUSH_CLAY_STRIPS":
        out = np.zeros_like(x)
        for i, cy in enumerate((-0.48, -0.08, 0.32)):
            offset = np.abs(y - (cy + 0.25 * x))
            out = np.maximum(out, (0.2 + 0.1 * i) * smooth(0.21, 0.15, offset))
        return out
    if name == "BRUSH_PINCH":
        return 0.62 * np.exp(-np.abs(d) / 0.075)
    if name == "BRUSH_SCRAPE":
        return np.minimum(0.8 * dome(x, y), 0.32 - 0.45 * (x + y) * 0.5)
    if name == "BRUSH_FILL":
        terrain = 0.34 * np.sin(x * 5.0) * np.cos(y * 4.0) + 0.1 * lumps(x, y)
        return np.maximum(terrain, 0.03 + 0.0 * x)
    if name == "BRUSH_GRAB":
        return 0.7 * np.exp(-((x - 0.2 - 0.25 * y) ** 2 / 0.11 + (y + 0.1) ** 2 / 0.3))
    if name == "BRUSH_SNAKE":
        s = np.clip((x + 0.8) / 1.6, 0.0, 1.0)
        return 0.55 * smooth(0.0, 0.1, x + 0.85) * np.exp(
            -((y - 0.42 * np.sin(x * 3.0)) / (0.28 - 0.2 * s)) ** 2)
    if name == "BRUSH_DRAW_SHARP":
        return -0.85 * np.exp(-np.abs(d) / 0.028)
    if name == "BRUSH_LAYER":
        return 0.22 * smooth(0.40, 0.33, np.abs(d))
    if name == "BRUSH_LAYER_HEIGHT":
        form = 0.5 * dome(x, y, 0.95)
        return form + 0.14 * smooth(0.36, 0.30, np.abs(d))
    if name == "BRUSH_NUDGE":
        return 0.45 * np.exp(-((y - 0.08 * np.tanh((x + 0.1) * 4)
                                - 0.3 * smooth(-0.1, 0.5, x)) / 0.2) ** 2)
    if name == "BRUSH_THUMB":
        # Clay smeared along the push, trailing off behind.
        return 0.55 * np.exp(-((y + 0.08 * x) / 0.3) ** 2) * smooth(-0.9, 0.35, x) * \
            smooth(0.68, 0.38, x)
    if name == "BRUSH_ROTATE":
        r = np.hypot(x, y)
        angle = np.arctan2(y, x)
        return 0.26 * np.sin(angle * 3.0 + r * 7.0) * smooth(0.95, 0.5, r) + 0.12
    if name == "BRUSH_ELASTIC":
        r = np.hypot(x, y)
        return 0.95 * np.exp(-r / 0.2)
    if name == "BRUSH_RELAX":
        return 0.28 * blob(x, y, 0.0, 0.0, 0.9)
    if name == "BRUSH_MULTIPLANE":
        return np.maximum(0.0, 0.62 - 1.2 * np.abs(d + 0.0))
    if name == "BRUSH_CLAY_THUMB":
        return -0.3 * blob(x, y, -0.32, 0.0, 0.42) + 0.48 * blob(x, y, 0.42, 0.0, 0.3)
    if name == "BRUSH_POSE":
        limb = np.maximum(
            0.5 * smooth(0.27, 0.17, np.abs(x + 0.28)) * (y > -0.1),
            0.5 * smooth(0.27, 0.17,
                         np.abs((y + 0.1) - (x + 0.28) * -0.85)) * (x > -0.28))
        return np.maximum(limb, 0.72 * dome(x + 0.28, y + 0.1, 0.34) / 0.34 * 0.5)
    if name == "TOOL_STAMP":
        return 1.1 * dome(x, y, 0.62)
    if name == "TOOL_TUBE":
        t = np.clip(0.55 * x + 0.55 * y, -0.6, 0.6)
        return 0.55 * np.sqrt(np.clip(
            0.3 ** 2 - (x - t) ** 2 - (y - t) ** 2, 0.0, None)) / 0.3
    return 0.12 * blob(x, y, 0.0, 0.0, 0.9)


def lit(h: np.ndarray, albedo: np.ndarray, pixel: float) -> np.ndarray:
    gy, gx = np.gradient(h, pixel)
    n = np.dstack((-gx, -gy, np.ones_like(h)))
    n /= np.linalg.norm(n, axis=2, keepdims=True)
    diffuse = np.clip((n * LIGHT).sum(axis=2), 0.0, 1.0)
    half = LIGHT + np.array([0.0, 0.0, 1.0])
    half /= np.linalg.norm(half)
    spec = np.clip((n * half).sum(axis=2), 0.0, 1.0) ** 48
    # Height itself reads as light too, so valleys sit in shade.
    shade = 0.26 + 0.86 * diffuse + 0.28 * np.clip(h, -0.6, 0.6)
    return np.clip(albedo * shade[..., None] + 0.22 * spec[..., None], 0.0, 1.0)


def arrow(d: ImageDraw.ImageDraw, pts, width: float = 13.0,
          ink=(255, 255, 255, 255), both: bool = False) -> None:
    n = SIZE * SS
    p = [((x + 1.0) * 0.5 * n, (y + 1.0) * 0.5 * n) for x, y in pts]
    dark = (16, 16, 16, 255)
    for ink_now, extra in ((dark, 7.0 * SS), (ink, 0.0)):
        w = int(width * SS + extra)
        d.line(p, fill=ink_now, width=w, joint="curve")
        ends = [(p[-2], p[-1])] + ([(p[1], p[0])] if both else [])
        for (x0, y0), (x1, y1) in ends:
            a = np.arctan2(y1 - y0, x1 - x0)
            size = 3.0 * width * SS + extra
            tip = (x1 + np.cos(a) * size * 0.8, y1 + np.sin(a) * size * 0.8)
            left = (x1 + np.cos(a + 2.0) * size * 0.75,
                    y1 + np.sin(a + 2.0) * size * 0.75)
            right = (x1 + np.cos(a - 2.0) * size * 0.75,
                     y1 + np.sin(a - 2.0) * size * 0.75)
            d.polygon([tip, left, right], fill=ink_now)


ARROWS = {
    "BRUSH_INFLATE": [[(-0.5, -0.5), (-0.74, -0.74)], [(0.5, -0.5), (0.74, -0.74)],
                      [(-0.5, 0.5), (-0.74, 0.74)], [(0.5, 0.5), (0.74, 0.74)]],
    "BRUSH_PINCH": [[(-0.72, 0.65), (-0.2, 0.25)], [(0.72, -0.62), (0.2, -0.2)]],
    "BRUSH_GRAB": [[(-0.65, 0.3), (0.28, 0.0)]],
    "BRUSH_SNAKE": [[(0.35, -0.72), (0.72, -0.56)]],
    "BRUSH_NUDGE": [[(-0.72, -0.5), (0.45, -0.5)]],
    "BRUSH_THUMB": [[(-0.5, -0.62), (0.45, -0.62)]],
    "BRUSH_ELASTIC": [[(0.0, -0.2), (0.0, -0.72)]],
    "BRUSH_SCRAPE": [[(-0.7, -0.72), (0.2, -0.72)]],
    "BRUSH_FLATTEN": [[(0.0, -0.84), (0.0, -0.46)]],
    "BRUSH_CLAY_THUMB": [[(-0.72, 0.68), (0.2, 0.68)]],
    "BRUSH_POSE": [[(0.5, -0.1), (0.6, 0.55)]],
}
# A curved arrow, as points.
ARROWS["BRUSH_ROTATE"] = [[(0.72 * np.cos(a), 0.72 * np.sin(a))
                           for a in np.linspace(-2.6, 1.3, 16)]]


def wires(im: Image.Image, name: str) -> None:
    d = ImageDraw.Draw(im)
    n = SIZE * SS
    bright = (245, 245, 245, 255)
    w = 3 * SS
    def P(x, y):
        return ((x + 1.0) * 0.5 * n, (y + 1.0) * 0.5 * n)
    if name == "BRUSH_SUBDIVIDE":
        # Coarse triangles on the left turn fine on the right.
        for x, step in ((-0.8, 0.8), (0.0, 0.2)):
            xs = np.arange(x, x + 0.8 + 1e-3, step)
            ys = np.arange(-0.8, 0.8 + 1e-3, step)
            for a in xs:
                d.line([P(a, -0.8), P(a, 0.8)], fill=bright, width=w)
            for b in ys:
                d.line([P(x, b), P(x + 0.8, b)], fill=bright, width=w)
            for a in xs[:-1]:
                for b in ys[:-1]:
                    d.line([P(a, b + step), P(a + step, b)], fill=bright, width=w)
    elif name == "BRUSH_COLLAPSE":
        for x, step in ((-0.8, 0.2), (0.0, 0.8)):
            xs = np.arange(x, x + 0.8 + 1e-3, step)
            ys = np.arange(-0.8, 0.8 + 1e-3, step)
            for a in xs:
                d.line([P(a, -0.8), P(a, 0.8)], fill=bright, width=w)
            for b in ys:
                d.line([P(x, b), P(x + 0.8, b)], fill=bright, width=w)
            for a in xs[:-1]:
                for b in ys[:-1]:
                    d.line([P(a, b + step), P(a + step, b)], fill=bright, width=w)
    elif name == "BRUSH_RELAX":
        # Bunched on the left, even on the right.
        v = np.linspace(-0.8, 0.8, 9)
        for i, a in enumerate(v):
            bent = [P(a + (0.08 * np.sin(b * 6.0 + i) if a < 0 else 0.0), b)
                    for b in np.linspace(-0.8, 0.8, 24)]
            d.line(bent, fill=bright, width=w)
            bent = [P(b, a + (0.08 * np.sin(b * 6.0 + i) if b < 0 else 0.0))
                    for b in np.linspace(-0.8, 0.8, 24)]
            d.line(bent, fill=bright, width=w)


def clay_icon(name: str) -> Image.Image:
    x, y = grid()
    n = x.shape[0]
    pixel = 2.0 / n
    h = height(name, x, y)
    albedo = np.broadcast_to(CLAY, h.shape + (3,)).copy()
    if name == "BRUSH_MASK":
        # What is masked goes dark, with the brush's soft edge.
        m = smooth(0.42, 0.34, np.abs(stroke_distance(x, y)))
        albedo = albedo * (1.0 - m[..., None]) + np.array([0.13, 0.13, 0.13]) * m[..., None]
    elif name == "BRUSH_FACE_SET":
        a = (x + 0.15 * y) < -0.05
        b = ~a & (y < 0.1)
        c = ~a & ~b
        albedo = np.where(a[..., None], [0.92, 0.92, 0.92], albedo)
        albedo = np.where(b[..., None], [0.55, 0.55, 0.55], albedo)
        albedo = np.where(c[..., None], [0.25, 0.25, 0.25], albedo)
    rgb = lit(h, albedo, pixel)
    # A rounded tile against whatever panel it sits on.
    q = np.abs(x)
    r = np.abs(y)
    corner = np.hypot(np.clip(q - 0.72, 0.0, None), np.clip(r - 0.72, 0.0, None))
    alpha = smooth(0.26, 0.25, corner) * (q < 0.98) * (r < 0.98)
    im = Image.fromarray(np.uint8(np.dstack((rgb, alpha)) * 255.0 + 0.5), "RGBA")
    wires(im, name)
    d = ImageDraw.Draw(im)
    for pts in ARROWS.get(name, []):
        arrow(d, pts)
    if name == "BRUSH_ADD":
        sign(d, True)
    if name == "BRUSH_SUBTRACT":
        sign(d, False)
    return im.resize((SIZE, SIZE), Image.Resampling.LANCZOS)


def sign(d: ImageDraw.ImageDraw, plus: bool) -> None:
    n = SIZE * SS
    cx, cy, s = 0.62, -0.62, 0.26
    P = lambda x, y: ((x + 1.0) * 0.5 * n, (y + 1.0) * 0.5 * n)  # noqa: E731
    w = 16 * SS
    for ink, extra in (((16, 16, 16, 255), 7 * SS), ((255, 255, 255, 255), 0)):
        d.line([P(cx - s, cy), P(cx + s, cy)], fill=ink, width=w + extra)
        if plus:
            d.line([P(cx, cy - s), P(cx, cy + s)], fill=ink, width=w + extra)


def sphere(rgb_of, rough: float = 0.45, metal: float = 0.0,
           emissive: float = 0.0, normal_of=None) -> Image.Image:
    x, y = grid()
    r = 0.92
    z2 = r * r - x * x - y * y
    z = np.sqrt(np.clip(z2, 0.0, None)) / r
    n = np.dstack((x / r, y / r, z))
    if normal_of is not None:
        n = normal_of(x, y, n)
    albedo = rgb_of(x, y, n)
    diffuse = np.clip((n * LIGHT).sum(axis=2), 0.0, 1.0)
    half = LIGHT + np.array([0.0, 0.0, 1.0])
    half /= np.linalg.norm(half)
    rough_map = np.broadcast_to(rough, x.shape)
    power = 2.0 / np.maximum(rough_map ** 4, 1e-3)
    spec = np.clip((n * half).sum(axis=2), 0.0, 1.0) ** power * (1.0 - rough_map) * 2.2
    if metal:
        # Metal reflects a simple studio: bright above, dark below.
        sky = np.clip(0.5 - 0.5 * n[..., 1] + 0.6 * n[..., 2] ** 8, 0.0, 1.0)
        rgb = albedo * (0.12 + 1.1 * sky[..., None]) + spec[..., None]
    else:
        rgb = albedo * (0.2 + 0.85 * diffuse[..., None]) + 0.5 * spec[..., None]
    rgb = rgb + emissive
    alpha = smooth(0.0, 0.012, z2)
    im = Image.fromarray(
        np.uint8(np.dstack((np.clip(rgb, 0.0, 1.0), alpha)) * 255.0 + 0.5), "RGBA")
    return im.resize((SIZE, SIZE), Image.Resampling.LANCZOS)


def flat(c):
    return lambda x, y, n: np.broadcast_to(np.array(c), x.shape + (3,)).copy()


def paint_icon(name: str) -> Image.Image:
    if name == "PAINT_BASE_COLOR":
        def rainbow(x, y, n):
            a = np.arctan2(y, x)
            return np.dstack((0.5 + 0.5 * np.cos(a), 0.5 + 0.5 * np.cos(a - 2.1),
                              0.5 + 0.5 * np.cos(a + 2.1)))
        return sphere(rainbow, rough=0.5)
    if name == "PAINT_ROUGHNESS":
        # Glossy on the lit side, matte on the other: the highlight spreads.
        x, y = grid()
        return sphere(flat((0.6, 0.6, 0.62)),
                      rough=np.clip(0.42 + 0.55 * (x + y), 0.2, 1.0))
    if name == "PAINT_METALLIC":
        return sphere(flat((0.82, 0.84, 0.88)), rough=0.2, metal=1.0)
    if name == "PAINT_NORMAL":
        def as_normals(x, y, n):
            return np.clip(n * 0.5 + 0.5, 0.0, 1.0) * np.array([1.0, 1.0, 1.0])
        def bumped(x, y, n):
            b = n.copy()
            b[..., 0] += 0.28 * np.sin(x * 16.0)
            b[..., 1] += 0.28 * np.sin(y * 16.0)
            return b / np.linalg.norm(b, axis=2, keepdims=True)
        return sphere(as_normals, rough=0.9, normal_of=bumped)
    if name == "PAINT_HEIGHT":
        def contour(x, y, n):
            v = 0.08 + 0.92 * n[..., 2]
            return np.dstack((v, v, v))
        def rings(x, y, n):
            b = n.copy()
            r = np.hypot(x, y)
            b[..., 0] += x / (r + 1e-3) * 0.4 * np.sin(r * 20.0)
            b[..., 1] += y / (r + 1e-3) * 0.4 * np.sin(r * 20.0)
            return b / np.linalg.norm(b, axis=2, keepdims=True)
        return sphere(contour, rough=0.8, normal_of=rings)
    if name == "PAINT_EMISSIVE":
        def glow(x, y, n):
            k = n[..., 2] ** 2
            return np.dstack((1.0 * k + 0.5, 0.75 * k + 0.1, 0.25 * k))
        return sphere(glow, rough=1.0, emissive=0.25)
    if name == "PAINT_SUBSURFACE":
        def wax(x, y, n):
            rim = 1.0 - n[..., 2]
            return np.dstack((0.98 - 0.05 * rim, 0.55 + 0.25 * (1.0 - rim),
                              0.45 + 0.2 * (1.0 - rim)))
        return sphere(wax, rough=0.5, emissive=0.12)
    raise KeyError(name)
