"""Formwright Sans: the UI typeface, generated from parameters.

A neo-grotesk built from a handful of primitives -- stems, bars,
superellipse bowls and stroked skeletons -- so its whole character is in
PARAMS below: weight, contrast, how square the curves are, proportions and
spacing. Change a number, run this, and look at the proof.

    python3 scripts/formwright_sans.py            # font + proof
    python3 scripts/formwright_sans.py --proof-only

Writes resources/fonts/FormwrightSans.ttf and build/formwright_sans_proof.png.
Needs fontTools, shapely and Pillow. Outlines are unions of the primitives,
so they are clean (no overlaps) and fill the same under any renderer.
"""
from __future__ import annotations

import argparse
import math
from pathlib import Path

from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from shapely import affinity
from shapely.geometry import LineString, MultiPolygon, Polygon, box
from shapely.geometry.polygon import orient
from shapely.ops import unary_union

ROOT = Path(__file__).resolve().parents[1]
FONT_OUT = ROOT / "resources" / "fonts" / "FormwrightSans.ttf"
PROOF_OUT = ROOT / "build" / "formwright_sans_proof.png"

# ---------------------------------------------------------------------------
# The design. Units are 1/1000 em.
PARAMS = dict(
    cap=700,         # cap height
    xh=530,          # x-height: large, for reading at 20 px
    asc=740,         # ascender (b d f h k l)
    o=10,            # overshoot of round shapes past the lines
    V=92,            # vertical stroke weight (~550 on a 400/700 scale)
    H=80,            # horizontal stroke weight: V > H is the contrast
    n=2.6,           # superellipse exponent: 2 is a circle, higher squarer
    width=1.0,       # scales every body width
    sb_straight=62,  # side bearing beside a stem
    sb_round=44,     # beside a bowl
    sb_diag=16,      # beside a diagonal
)

P = PARAMS
FIRST, LAST = 32, 126


def desc() -> float:
    # Descender mirrors the ascender about the x-height's middle, so a
    # rotated b is a q.
    return P["xh"] - P["asc"]


# ---------------------------------------------------------------------------
# Primitives. Every one returns a shapely geometry in font units.

def rect(x0, y0, x1, y1):
    return box(min(x0, x1), min(y0, y1), max(x0, x1), max(y0, y1))


def vbar(x, y0, y1, w=None):
    """A stem, left edge at x."""
    return rect(x, y0, x + (w or P["V"]), y1)


def hbar(x0, x1, y, h=None):
    """A bar, bottom edge at y."""
    return rect(x0, y, x1, y + (h or P["H"]))


def se_points(cx, cy, rx, ry, t0, t1, n=None, step=1.0):
    """Superellipse points from angle t0 to t1 (degrees, either way)."""
    n = n or P["n"]
    count = max(4, int(abs(t1 - t0) / step))
    pts = []
    for i in range(count + 1):
        t = math.radians(t0 + (t1 - t0) * i / count)
        c, s = math.cos(t), math.sin(t)
        pts.append((cx + rx * math.copysign(abs(c) ** (2 / n), c),
                    cy + ry * math.copysign(abs(s) ** (2 / n), s)))
    return pts


def blob(cx, cy, rx, ry, n=None):
    return Polygon(se_points(cx, cy, rx, ry, 0, 360, n))


def ring(cx, cy, rx, ry, V=None, H=None):
    """A bowl: outer radii rx, ry; the counter is the stroke weights in."""
    V = V or P["V"]
    H = H or P["H"]
    return blob(cx, cy, rx, ry).difference(
        blob(cx, cy, rx - V, ry - H, P["n"] + 0.25))


def stroke(pts, w=None):
    """A stroked skeleton with flat ends. Built in a space stretched by V/H
    vertically, so horizontal runs come out H thick and vertical ones V."""
    k = P["V"] / P["H"]
    line = LineString([(x, y * k) for x, y in pts])
    g = line.buffer((w or P["V"]) / 2, cap_style="flat", join_style="round",
                    quad_segs=24)
    return affinity.scale(g, 1, 1 / k, origin=(0, 0))


def line(x0, y0, x1, y1, w=None):
    return stroke([(x0, y0), (x1, y1)], w)


def arc(cx, cy, rx, ry, t0, t1):
    """Skeleton radii: the stroke is centred on this curve."""
    return se_points(cx, cy, rx, ry, t0, t1)


def top(g, y):
    return g.intersection(rect(-2000, y, 4000, 4000))


def bottom(g, y):
    return g.intersection(rect(-2000, -4000, 4000, y))


def left(g, x):
    return g.intersection(rect(-4000, -2000, x, 4000))


def right(g, x):
    return g.intersection(rect(x, -2000, 4000, 4000))


def clip(g, x0, y0, x1, y1):
    return g.intersection(rect(x0, y0, x1, y1))


def cut(g, x0, y0, x1, y1):
    return g.difference(rect(x0, y0, x1, y1))


def U(*gs):
    return unary_union([g for g in gs if g is not None and not g.is_empty])


def mirror(g, w):
    return affinity.scale(g, -1, 1, origin=(w / 2, 0))


def turn(g, w, cy):
    """Rotated half a turn about the middle of the body."""
    return affinity.rotate(g, 180, origin=(w / 2, cy))


def dot(cx, y0, size=None):
    s = size or P["V"] * 1.18
    return blob(cx, y0 + s / 2, s / 2, s / 2, 3.2)


def W(w):
    return w * P["width"]


# ---------------------------------------------------------------------------
# Shared constructions.

def arch(x0, w, y_top, depth, stems=True):
    """n's shoulder: a bowl's top half from the left stem to the right."""
    ry = depth
    cy = y_top + P["o"] - ry
    g = top(ring(x0 + w / 2, cy, w / 2, ry), cy)
    if stems:
        g = U(g, vbar(x0 + w - P["V"], 0, cy + 1))
    return g


def dbowl(x0, x1, y0, y1):
    """D's bowl: straight bars from the stem, a half superellipse beyond."""
    ry = (y1 - y0) / 2
    cy = (y0 + y1) / 2
    rx = min(ry * 1.02, x1 - x0 - P["V"])
    cx = x1 - rx
    half = right(ring(cx, cy, rx, ry), cx)
    return U(half, hbar(x0, cx + 1, y1 - P["H"]), hbar(x0, cx + 1, y0))


def s_shape(w, y0, y1, bias=0.52):
    """An S between y0 and y1: two lobes on one stroked spine, its ends
    horizontal where the spine runs vertical."""
    V, H, o = P["V"], P["H"], P["o"]
    rx = w / 2 - V / 2
    ym = y0 + (y1 - y0) * bias
    top_y, bot_y = y1 + o - H / 2, y0 - o + H / 2
    ry1 = (top_y - ym) / 2
    ry2 = (ym - bot_y) / 2
    c1, c2 = ym + ry1, bot_y + ry2
    cx = w / 2
    spine = arc(cx, c1, rx * 0.97, ry1, 10, 270) + arc(cx, c2, rx, ry2, 90, -170)[1:]
    return stroke(spine)


# ---------------------------------------------------------------------------
# Glyphs: each returns (shape, body width, left kind, right kind). Kinds
# pick the side bearing: S stem, R round, D diagonal, or a number.

G = {}


def glyph(ch):
    def register(fn):
        G[ch] = fn
        return fn
    return register


# lowercase ------------------------------------------------------------------

@glyph("o")
def _o():
    w = W(500)
    xh, o = P["xh"], P["o"]
    return ring(w / 2, xh / 2, w / 2, xh / 2 + o), w, "R", "R"


@glyph("n")
def _n():
    w = W(440)
    return U(vbar(0, 0, P["xh"]), arch(0, w, P["xh"], P["xh"] * 0.42)), w, "S", "S"


@glyph("m")
def _m():
    w = W(700)
    half = (w + P["V"]) / 2
    return U(vbar(0, 0, P["xh"]), arch(0, half, P["xh"], P["xh"] * 0.40),
             arch(half - P["V"], w - half + P["V"], P["xh"], P["xh"] * 0.40)), w, "S", "S"


@glyph("h")
def _h():
    w = W(440)
    return U(vbar(0, 0, P["asc"]), arch(0, w, P["xh"], P["xh"] * 0.42)), w, "S", "S"


@glyph("u")
def _u():
    g, w, _, _ = _n()
    return turn(g, w, P["xh"] / 2), w, "S", "S"


@glyph("r")
def _r():
    w = W(290)
    xh, V = P["xh"], P["V"]
    shoulder = arch(0, W(440), xh, xh * 0.42, stems=False)
    return U(vbar(0, 0, xh), clip(shoulder, 0, 0, w, 2000)), w, "S", 20


@glyph("b")
def _b():
    w = W(500)
    xh, o = P["xh"], P["o"]
    bowl = ring(w / 2, xh / 2, w / 2, xh / 2 + o)
    return U(vbar(0, 0, P["asc"]), right(bowl, P["V"] / 2)), w, "S", "R"


@glyph("d")
def _d():
    g, w, _, _ = _b()
    return mirror(g, w), w, "R", "S"


@glyph("q")
def _q():
    g, w, _, _ = _b()
    return turn(g, w, P["xh"] / 2), w, "R", "S"


@glyph("p")
def _p():
    g, w, _, _ = _q()
    return mirror(g, w), w, "S", "R"


@glyph("c")
def _c():
    w = W(460)
    xh, o = P["xh"], P["o"]
    g = ring(w / 2, xh / 2, w / 2, xh / 2 + o)
    return cut(g, w / 2 + 10, xh * 0.27, w + 100, xh * 0.73), w, "R", 30


@glyph("e")
def _e():
    w = W(480)
    xh, o, V, H = P["xh"], P["o"], P["V"], P["H"]
    g = ring(w / 2, xh / 2, w / 2, xh / 2 + o)
    bar_y = xh * 0.47
    g = cut(g, w / 2 + 10, xh * 0.24, w + 100, bar_y)
    return U(g, hbar(V / 2, w - V / 2, bar_y)), w, "R", 34


@glyph("a")
def _a():
    w = W(460)
    xh, o, V, H = P["xh"], P["o"], P["V"], P["H"]
    join = xh * 0.62
    shoulder = top(ring(w / 2, join, w / 2, xh + o - join), join)
    shoulder = cut(shoulder, -100, join - 10, w * 0.32, xh * 0.80)
    bowl_top = xh * 0.58
    ry = (bowl_top + o) / 2
    bowl = left(ring(w / 2 - 12, bowl_top - ry, w / 2 - 12, ry), w - V / 2)
    return U(vbar(w - V, 0, join + 1), shoulder, bowl), w, 36, "S"


@glyph("s")
def _s():
    w = W(420)
    return s_shape(w, 0, P["xh"]), w, 36, 36


@glyph("g")
def _g():
    w = W(500)
    xh, o, V = P["xh"], P["o"], P["V"]
    bowl = ring(w / 2, xh / 2, w / 2, xh / 2 + o)
    d = desc()
    ry = 150
    cy = d + ry - o
    hook = bottom(ring(w / 2, cy, w / 2 - 4, ry), cy)
    hook = cut(hook, -100, -1000, w * 0.10, cy)
    return U(left(bowl, w - V / 2), vbar(w - V, cy - 1, xh), hook), w, "R", "S"


@glyph("f")
def _f():
    w = W(300)
    V, H, xh, asc, o = P["V"], P["H"], P["xh"], P["asc"], P["o"]
    x0 = 30
    rx, ry = 130, 150
    cy = asc + o - ry
    hook = top(ring(x0 + rx, cy, rx, ry), cy)
    return U(vbar(x0, 0, cy + 1), hook, hbar(0, w - 20, xh - H)), w, 12, 4


@glyph("t")
def _t():
    w = W(300)
    V, H, xh, o = P["V"], P["H"], P["xh"], P["o"]
    x0 = 50
    rx, ry = 125, 130
    cy = ry - o
    hook = bottom(ring(x0 + rx, cy, rx, ry), cy)
    hook = cut(hook, x0 + rx + 40, -100, 2000, cy + 1)
    return U(vbar(x0, cy - 1, xh + 120), hook, hbar(0, w - 30, xh - H)), w, 12, 8


@glyph("i")
def _i():
    V = P["V"]
    return U(vbar(0, 0, P["xh"]), dot(V / 2, P["xh"] + 95)), V, "S", "S"


@glyph("j")
def _j():
    V, xh, o = P["V"], P["xh"], P["o"]
    w = 200
    d = desc()
    rx, ry = 150, 150
    cy = d + ry - o
    hook = bottom(ring(w - rx, cy, rx, ry), cy)
    return U(vbar(w - V, cy - 1, xh), hook, dot(w - V / 2, xh + 95)), w, -40, "S"


@glyph("l")
def _l():
    return vbar(0, 0, P["asc"]), P["V"], "S", "S"


@glyph("k")
def _k():
    w = W(450)
    xh, V = P["xh"], P["V"]
    arm = line(V * 0.5, xh * 0.30, w - V * 0.45, xh + 60)
    leg = line(V + 90, xh * 0.50, w - V * 0.25, -60)
    return U(vbar(0, 0, P["asc"]), clip(U(arm, leg), V / 2, 0, w, xh)), w, "S", "D"


@glyph("v")
def _v():
    w = W(470)
    xh, V = P["xh"], P["V"]
    g = U(line(V * 0.45, xh + 80, w / 2, -60), line(w - V * 0.45, xh + 80, w / 2, -60))
    return clip(g, 0, 0, w, xh), w, "D", "D"


@glyph("w")
def _w():
    w = W(700)
    xh, V = P["xh"], P["V"]
    q = w / 4
    g = U(line(V * 0.4, xh + 80, q, -60), line(2 * q, xh + 80, q, -60),
          line(2 * q, xh + 80, 3 * q, -60), line(w - V * 0.4, xh + 80, 3 * q, -60))
    return clip(g, 0, 0, w, xh), w, "D", "D"


@glyph("x")
def _x():
    w = W(460)
    xh, V = P["xh"], P["V"]
    g = U(line(V * 0.4, -30, w - V * 0.4, xh + 30), line(V * 0.4, xh + 30, w - V * 0.4, -30))
    return clip(g, 0, 0, w, xh), w, "D", "D"


@glyph("y")
def _y():
    w = W(470)
    xh, V = P["xh"], P["V"]
    d = desc()
    left_stroke = line(V * 0.45, xh + 80, w / 2 + 10, -20)
    right_stroke = line(w - V * 0.45, xh + 80, w * 0.16, d - 40)
    g = U(clip(left_stroke, 0, 0, w, xh), clip(right_stroke, 0, d, w, xh))
    return g, w, "D", "D"


@glyph("z")
def _z():
    w = W(420)
    xh, V, H = P["xh"], P["V"], P["H"]
    diag = clip(line(V * 0.35, H * 0.8, w - V * 0.35, xh - H * 0.8), 0, 0, w, xh)
    return U(hbar(10, w, xh - H), hbar(0, w, 0), diag), w, 30, 30


# uppercase ------------------------------------------------------------------

@glyph("H")
def _H():
    w = W(580)
    cap, V, H = P["cap"], P["V"], P["H"]
    return U(vbar(0, 0, cap), vbar(w - V, 0, cap), hbar(V / 2, w - V / 2, cap * 0.49 - H / 2)), w, "S", "S"


@glyph("I")
def _I():
    return vbar(0, 0, P["cap"]), P["V"], "S", "S"


@glyph("E")
def _E():
    w = W(470)
    cap, H = P["cap"], P["H"]
    return U(vbar(0, 0, cap), hbar(0, w, cap - H), hbar(0, w - 30, cap * 0.49 - H / 2), hbar(0, w, 0)), w, "S", 36


@glyph("F")
def _F():
    w = W(450)
    cap, H = P["cap"], P["H"]
    return U(vbar(0, 0, cap), hbar(0, w, cap - H), hbar(0, w - 30, cap * 0.47 - H / 2)), w, "S", 30


@glyph("L")
def _L():
    w = W(430)
    return U(vbar(0, 0, P["cap"]), hbar(0, w, 0)), w, "S", 24


@glyph("T")
def _T():
    w = W(520)
    cap, V, H = P["cap"], P["V"], P["H"]
    return U(hbar(0, w, cap - H), vbar(w / 2 - V / 2, 0, cap)), w, 20, 20


@glyph("O")
def _O():
    w = W(660)
    cap, o = P["cap"], P["o"]
    return ring(w / 2, cap / 2, w / 2, cap / 2 + o), w, "R", "R"


@glyph("Q")
def _Q():
    g, w, _, _ = _O()
    tail = line(w * 0.62, P["cap"] * 0.20, w + 20, -70)
    return U(g, clip(tail, 0, -80, w + 10, P["cap"] * 0.30)), w, "R", "R"


@glyph("C")
def _C():
    w = W(610)
    cap, o = P["cap"], P["o"]
    g = ring(w / 2, cap / 2, w / 2, cap / 2 + o)
    return cut(g, w / 2 + 20, cap * 0.30, w + 100, cap * 0.70), w, "R", 36


@glyph("G")
def _G():
    w = W(640)
    cap, o, V, H = P["cap"], P["o"], P["V"], P["H"]
    g = ring(w / 2, cap / 2, w / 2, cap / 2 + o)
    bar = cap * 0.44
    g = cut(g, w / 2 + 20, bar, w + 100, cap * 0.72)
    return U(g, hbar(w * 0.52, w, bar - H), vbar(w - V, cap * 0.18, bar)), w, "R", "S"


@glyph("D")
def _D():
    w = W(610)
    cap = P["cap"]
    return U(vbar(0, 0, cap), dbowl(0, w, 0, cap)), w, "S", "R"


@glyph("P")
def _P():
    w = W(540)
    cap = P["cap"]
    return U(vbar(0, 0, cap), dbowl(0, w, cap * 0.40, cap)), w, "S", "R"


@glyph("R")
def _R():
    w = W(560)
    cap, V = P["cap"], P["V"]
    leg = clip(line(w * 0.46, cap * 0.44, w - V * 0.35, -60), 0, 0, w, cap)
    return U(vbar(0, 0, cap), dbowl(0, w - 20, cap * 0.40, cap), leg), w, "S", "D"


@glyph("B")
def _B():
    w = W(560)
    cap, H = P["cap"], P["H"]
    mid = cap * 0.535
    return U(vbar(0, 0, cap), dbowl(0, w - 36, mid - H, cap), dbowl(0, w, 0, mid)), w, "S", "R"


@glyph("J")
def _J():
    w = W(430)
    cap, V, o = P["cap"], P["V"], P["o"]
    rx, ry = w / 2, 190
    cy = ry - o
    hook = bottom(ring(w - rx, cy, rx, ry), cy)
    return U(vbar(w - V, cy - 1, cap), hook), w, 24, "S"


@glyph("U")
def _U():
    w = W(570)
    cap, V, o = P["cap"], P["V"], P["o"]
    ry = 250
    cy = ry - o
    return U(vbar(0, cy - 1, cap), vbar(w - V, cy - 1, cap), bottom(ring(w / 2, cy, w / 2, ry), cy)), w, "S", "S"


@glyph("K")
def _K():
    w = W(560)
    cap, V = P["cap"], P["V"]
    arm = line(V * 0.5, cap * 0.28, w - V * 0.4, cap + 70)
    leg = line(V + 110, cap * 0.50, w - V * 0.2, -70)
    return U(vbar(0, 0, cap), clip(U(arm, leg), V / 2, 0, w, cap)), w, "S", "D"


@glyph("M")
def _M():
    w = W(720)
    cap, V = P["cap"], P["V"]
    g = U(line(V * 0.8, cap + 80, w / 2, -40), line(w - V * 0.8, cap + 80, w / 2, -40))
    g = clip(g, V / 2, 0, w - V / 2, cap)
    return U(vbar(0, 0, cap), vbar(w - V, 0, cap), g), w, "S", "S"


@glyph("N")
def _N():
    w = W(590)
    cap, V = P["cap"], P["V"]
    g = clip(line(V * 0.6, cap + 60, w - V * 0.6, -60), V / 2, 0, w - V / 2, cap)
    return U(vbar(0, 0, cap), vbar(w - V, 0, cap), g), w, "S", "S"


@glyph("A")
def _A():
    w = W(620)
    cap, V, H = P["cap"], P["V"], P["H"]
    g = U(line(-V * 0.2, -60, w / 2, cap + 70), line(w + V * 0.2, -60, w / 2, cap + 70))
    g = clip(g, 0, 0, w, cap)
    return U(g, clip(hbar(0, w, cap * 0.24), w * 0.15, 0, w * 0.85, cap)), w, "D", "D"


@glyph("V")
def _V():
    w = W(610)
    cap, V = P["cap"], P["V"]
    g = U(line(V * 0.2, cap + 70, w / 2, -60), line(w - V * 0.2, cap + 70, w / 2, -60))
    return clip(g, 0, 0, w, cap), w, "D", "D"


@glyph("W")
def _W():
    w = W(880)
    cap, V = P["cap"], P["V"]
    q = w / 4
    g = U(line(V * 0.2, cap + 70, q, -60), line(2 * q, cap + 70, q, -60),
          line(2 * q, cap + 70, 3 * q, -60), line(w - V * 0.2, cap + 70, 3 * q, -60))
    return clip(g, 0, 0, w, cap), w, "D", "D"


@glyph("X")
def _X():
    w = W(590)
    cap, V = P["cap"], P["V"]
    g = U(line(V * 0.2, -40, w - V * 0.2, cap + 40), line(V * 0.2, cap + 40, w - V * 0.2, -40))
    return clip(g, 0, 0, w, cap), w, "D", "D"


@glyph("Y")
def _Y():
    w = W(590)
    cap, V = P["cap"], P["V"]
    mid = cap * 0.42
    g = U(line(V * 0.2, cap + 60, w / 2, mid - 30), line(w - V * 0.2, cap + 60, w / 2, mid - 30))
    return U(clip(g, 0, mid, w, cap), vbar(w / 2 - V / 2, 0, mid + 20)), w, "D", "D"


@glyph("Z")
def _Z():
    w = W(540)
    cap, V, H = P["cap"], P["V"], P["H"]
    diag = clip(line(V * 0.3, H * 0.8, w - V * 0.3, cap - H * 0.8), 0, 0, w, cap)
    return U(hbar(16, w, cap - H), hbar(0, w, 0), diag), w, 30, 30


@glyph("S")
def _S():
    w = W(540)
    return s_shape(w, 0, P["cap"]), w, 36, 36


# figures: tabular, one advance for all ----------------------------------

FIG = 500


def fig(g, body):
    return g, body, (FIG - body) / 2 + 30, (FIG - body) / 2 + 30


@glyph("0")
def _0():
    w = W(470)
    cap, o = P["cap"], P["o"]
    return fig(ring(w / 2, cap / 2, w / 2, cap / 2 + o), w)


@glyph("1")
def _1():
    w = W(300)
    cap, V = P["cap"], P["V"]
    x = w - V
    flag = clip(line(x + V / 2, cap - 20, 0, cap * 0.72), 0, 0, x + 1, cap)
    return fig(U(vbar(x, 0, cap), flag), w)


@glyph("2")
def _2():
    w = W(460)
    cap, V, H, o = P["cap"], P["V"], P["H"], P["o"]
    ry = cap * 0.27
    cy = cap + o - H / 2 - ry
    rx = w / 2 - V / 2
    spine = arc(w / 2, cy, rx, ry, 175, -20) + [(V / 2, H)]
    return fig(U(stroke(spine), hbar(0, w, 0)), w)


@glyph("3")
def _3():
    w = W(460)
    cap, V, H, o = P["cap"], P["V"], P["H"], P["o"]
    ym = cap * 0.55
    top_y, bot_y = cap + o - H / 2, -o + H / 2
    ry1, ry2 = (top_y - ym) / 2, (ym - bot_y) / 2
    rx = w / 2 - V / 2
    upper = arc(w / 2, ym + ry1, rx * 0.92, ry1, 170, -90)
    lower = arc(w / 2, bot_y + ry2, rx, ry2, 90, -175)
    return fig(U(stroke(upper), stroke(lower)), w)


@glyph("4")
def _4():
    w = W(490)
    cap, V, H = P["cap"], P["V"], P["H"]
    x = w - V - 50
    bar = cap * 0.26
    diag = clip(line(x + V * 0.6, cap + 40, V * 0.1, bar), 0, bar, x + V, cap)
    return fig(U(vbar(x, 0, cap), hbar(0, w, bar), diag), w)


@glyph("5")
def _5():
    w = W(460)
    cap, V, H, o = P["cap"], P["V"], P["H"], P["o"]
    ry = cap * 0.33
    cy = -o + H / 2 + ry
    rx = w / 2 - V / 2
    bowl = arc(w / 2, cy, rx, ry, 140, -175)
    return fig(U(hbar(V * 0.2, w - 10, cap - H), vbar(V * 0.2, cap * 0.50, cap),
                 stroke(bowl)), w)


@glyph("6")
def _6():
    w = W(470)
    cap, V, H, o = P["cap"], P["V"], P["H"], P["o"]
    ry = cap * 0.33
    cy = ry - o
    low = ring(w / 2, cy, w / 2, ry + 0.0)
    rx = w / 2 - V / 2
    big_ry = cap + o - H / 2 - cy
    rise = arc(w / 2, cy, rx, big_ry, 185, 60)
    return fig(U(low, stroke(rise)), w)


@glyph("9")
def _9():
    g, body, a, b = _6()
    return turn(g, body, P["cap"] / 2), body, a, b


@glyph("7")
def _7():
    w = W(450)
    cap, V, H = P["cap"], P["V"], P["H"]
    diag = clip(line(w - V * 0.5, cap - H / 2, w * 0.30, -60), 0, 0, w, cap - H + 1)
    return fig(U(hbar(0, w, cap - H), diag), w)


@glyph("8")
def _8():
    w = W(480)
    cap, o, H = P["cap"], P["o"], P["H"]
    ym = cap * 0.555
    ry1 = (cap + o - ym + H) / 2
    ry2 = (ym + o) / 2
    return fig(U(ring(w / 2, cap + o - ry1, w / 2 - 22, ry1), ring(w / 2, ry2 - o, w / 2, ry2)), w)


# punctuation and symbols ------------------------------------------------

def tall():
    return P["asc"], desc()


@glyph(" ")
def _space():
    return Polygon(), 150, 30, 30


@glyph(".")
def _period():
    s = P["V"] * 1.18
    return dot(s / 2, 0), s, 50, 50


@glyph(",")
def _comma():
    s = P["V"] * 1.18
    tail = clip(line(s * 0.62, s * 0.5, s * 0.05, -150), 0, -150, s, s * 0.5)
    return U(dot(s / 2, 0), tail), s, 50, 50


@glyph(":")
def _colon():
    s = P["V"] * 1.18
    return U(dot(s / 2, 0), dot(s / 2, P["xh"] - s)), s, 56, 56


@glyph(";")
def _semicolon():
    g, s, _, _ = _comma()
    return U(g, dot(s / 2, P["xh"] - s)), s, 56, 56


@glyph("!")
def _excl():
    V, cap = P["V"], P["cap"]
    s = V * 1.18
    return U(vbar((s - V) / 2, cap * 0.30, cap), dot(s / 2, 0)), s, 60, 60


@glyph("?")
def _question():
    w = W(400)
    cap, V, H, o = P["cap"], P["V"], P["H"], P["o"]
    ry = cap * 0.25
    cy = cap + o - H / 2 - ry
    rx = w / 2 - V / 2
    spine = arc(w / 2, cy, rx, ry, 170, -90) + [(w / 2, cap * 0.28)]
    return U(stroke(spine), dot(w / 2, 0)), w, 30, 30


@glyph("'")
def _quote():
    V, cap = P["V"], P["cap"]
    return vbar(0, cap * 0.66, cap), V, 60, 60


@glyph('"')
def _dquote():
    V, cap = P["V"], P["cap"]
    return U(vbar(0, cap * 0.66, cap), vbar(V + 70, cap * 0.66, cap)), 2 * V + 70, 60, 60


@glyph("`")
def _grave():
    V, xh = P["V"], P["xh"]
    return clip(line(0, xh + 210, 150, xh + 90), 0, xh + 80, 170, xh + 220), 170, 60, 60


@glyph("-")
def _hyphen():
    return hbar(0, 300, P["xh"] * 0.5 - P["V"] / 2, P["V"]), 300, 40, 40


@glyph("_")
def _underscore():
    return hbar(0, 520, -140, P["H"]), 520, 0, 0


@glyph("=")
def _equals():
    xh, H = P["xh"], P["H"]
    c = xh * 0.5
    return U(hbar(0, 460, c + 50), hbar(0, 460, c - 50 - H)), 460, 50, 50


@glyph("+")
def _plus():
    xh, V, H = P["xh"], P["V"], P["H"]
    c = xh * 0.5
    return U(hbar(0, 460, c - H / 2), vbar(230 - V / 2, c - 230, c + 230)), 460, 50, 50


@glyph("*")
def _asterisk():
    V, cap = P["V"], P["cap"]
    cx, cy, r = 190, cap - 175, 165
    arms = [line(cx, cy, cx + r * math.cos(math.radians(a)),
                 cy + r * math.sin(math.radians(a)), V * 0.85)
            for a in (90, 150, 210, 270, 330, 30)]
    return U(*arms), 380, 30, 30


@glyph("/")
def _slash():
    asc, d = tall()
    return clip(line(0, d - 20, 330, asc + 20), 0, d, 330, asc), 330, 10, 10


@glyph("\\")
def _backslash():
    asc, d = tall()
    return clip(line(0, asc + 20, 330, d - 20), 0, d, 330, asc), 330, 10, 10


@glyph("|")
def _bar():
    asc, d = tall()
    return vbar(0, d, asc), P["V"], 80, 80


def paren(open_left=True):
    asc, d = tall()
    w = 200
    V = P["V"]
    cy = (asc + d) / 2
    ry = (asc - d) / 2
    g = stroke(arc(w, cy, w - V / 2, ry, 110, 250))
    g = clip(g, 0, d, w, asc)
    return (g if open_left else mirror(g, w)), w, 50, 30


@glyph("(")
def _lparen():
    g, w, a, b = paren(True)
    return g, w, a, b


@glyph(")")
def _rparen():
    g, w, a, b = paren(False)
    return g, w, b, a


@glyph("[")
def _lbracket():
    asc, d = tall()
    H = P["H"]
    return U(vbar(0, d, asc), hbar(0, 200, asc - H), hbar(0, 200, d)), 200, "S", 20


@glyph("]")
def _rbracket():
    g, w, a, b = _lbracket()
    return mirror(g, w), w, b, a


@glyph("{")
def _lbrace():
    asc, d = tall()
    V, H = P["V"], P["H"]
    w, x, r = 250, 110, 110
    cy = (asc + d) / 2
    spine = (arc(x + r + V / 2, asc - H / 2 - r, r, r, 90, 180)
             + [(x + V / 2, cy + 70), (V * 0.3, cy), (x + V / 2, cy - 70)]
             + arc(x + r + V / 2, d + H / 2 + r, r, r, 180, 270))
    return clip(stroke(spine), 0, d, w, asc), w, 30, 20


@glyph("}")
def _rbrace():
    g, w, a, b = _lbrace()
    return mirror(g, w), w, b, a


@glyph("<")
def _less():
    xh, V = P["xh"], P["V"]
    c = xh * 0.5
    g = stroke([(430, c + 230), (V * 0.3, c), (430, c - 230)])
    return clip(g, 0, c - 260, 430, c + 260), 430, 40, 40


@glyph(">")
def _greater():
    g, w, a, b = _less()
    return mirror(g, w), w, b, a


@glyph("^")
def _caret():
    cap, V = P["cap"], P["V"]
    g = stroke([(0, cap * 0.55), (220, cap - V * 0.3), (440, cap * 0.55)])
    return clip(g, 0, cap * 0.5, 440, cap), 440, 30, 30


@glyph("~")
def _tilde():
    xh = P["xh"]
    c = xh * 0.5
    pts = [(x, c + 55 * math.sin((x / 460) * 2 * math.pi)) for x in range(0, 461, 10)]
    return stroke(pts, P["V"] * 0.95), 460, 40, 40


@glyph("#")
def _hash():
    cap, V, H = P["cap"], P["V"], P["H"]
    w = 520
    g = U(line(170, -10, 230, cap + 10, V * 0.9), line(330, -10, 390, cap + 10, V * 0.9))
    g = clip(g, 0, 0, w, cap)
    return U(g, hbar(20, w, cap * 0.66), hbar(0, w - 20, cap * 0.30)), w, 20, 20


@glyph("$")
def _dollar():
    g, w, a, b = _S()
    V = P["V"]
    return U(g, vbar(w / 2 - V * 0.4, -90, P["cap"] + 90, V * 0.8)), w, a, b


@glyph("%")
def _percent():
    cap, o = P["cap"], P["o"]
    V, H = P["V"] * 0.85, P["H"] * 0.85
    r = 125
    g = U(ring(r, cap - r, r, r, V, H), ring(660 - r, r - o, r, r, V, H),
          clip(line(180, -30, 480, cap + 30, P["V"] * 0.85), 0, 0, 660, cap))
    return g, 660, 30, 30


@glyph("&")
def _amp():
    cap, V, H, o = P["cap"], P["V"], P["H"], P["o"]
    w = 600
    loop_ry = 150
    upper = ring(220, cap + o - loop_ry, 140, loop_ry)
    ry = cap * 0.30
    cy = ry - o + H / 2
    bowl = [(150, cap - 280)] + arc(250, cy, 220, ry, 150, 350) + [(w - 70, cap * 0.40)]
    leg = clip(line(250, cap - 290, w - 20, -40), 0, 0, w, cap)
    return U(upper, stroke(bowl), leg), w, 36, 20


@glyph("@")
def _at():
    cap, V, H, o = P["cap"], P["V"], P["H"], P["o"]
    w = 820
    Vt, Ht = V * 0.8, H * 0.8
    cy = cap * 0.40
    outer = ring(w / 2, cy, w / 2, 400, Vt, Ht)
    outer = cut(outer, w / 2 + 40, cy - 330, w + 100, cy - 90)
    inner = ring(w * 0.45, cy, 150, 190, Vt, Ht)
    stem = vbar(w * 0.45 + 150 - Vt, cy - 190, cy + 190, Vt)
    return U(outer, inner, stem), w, 30, 30


# ---------------------------------------------------------------------------
# The font.

SIDE = {"S": "sb_straight", "R": "sb_round", "D": "sb_diag"}


def side(kind):
    return P[SIDE[kind]] if isinstance(kind, str) else kind


def build_glyph(ch):
    shape, body, lk, rk = G[ch]()
    lsb, rsb = side(lk), side(rk)
    shape = affinity.translate(shape, lsb, 0) if not shape.is_empty else shape
    return shape, round(lsb + body + rsb)


def polygons(shape):
    if shape.is_empty:
        return []
    if isinstance(shape, Polygon):
        return [shape]
    return [g for g in getattr(shape, "geoms", []) if isinstance(g, Polygon)]


def draw(pen, shape):
    for poly in polygons(shape):
        # TrueType: outer contours clockwise, counters anticlockwise.
        poly = orient(poly.simplify(0.6), sign=-1.0)
        for ring_ in [poly.exterior, *poly.interiors]:
            pts = [(round(x), round(y)) for x, y in list(ring_.coords)[:-1]]
            pts = [p for i, p in enumerate(pts) if p != pts[i - 1]]
            if len(pts) < 3:
                continue
            pen.moveTo(pts[0])
            for p in pts[1:]:
                pen.lineTo(p)
            pen.closePath()


def build_font(path: Path):
    chars = [chr(c) for c in range(FIRST, LAST + 1)]
    missing = [c for c in chars if c not in G]
    if missing:
        raise SystemExit("no design for: " + "".join(missing))
    names = {c: ("space" if c == " " else f"uni{ord(c):04X}") for c in chars}
    order = [".notdef"] + [names[c] for c in chars]
    fb = FontBuilder(1000, isTTF=True)
    fb.setupGlyphOrder(order)
    fb.setupCharacterMap({ord(c): names[c] for c in chars})
    glyphs, metrics = {}, {}
    pen = TTGlyphPen(None)
    draw(pen, rect(50, 0, 450, P["cap"]).difference(rect(110, 60, 390, P["cap"] - 60)))
    glyphs[".notdef"] = pen.glyph()
    metrics[".notdef"] = (500, 50)
    for c in chars:
        shape, advance = build_glyph(c)
        pen = TTGlyphPen(None)
        draw(pen, shape)
        glyphs[names[c]] = pen.glyph()
        lsb = int(shape.bounds[0]) if not shape.is_empty else 0
        metrics[names[c]] = (advance, lsb)
    fb.setupGlyf(glyphs)
    fb.setupHorizontalMetrics(metrics)
    asc, d = P["asc"] + 60, desc() - 40
    fb.setupHorizontalHeader(ascent=round(asc), descent=round(d))
    fb.setupNameTable({"familyName": "Formwright Sans", "styleName": "Regular",
                       "psName": "FormwrightSans-Regular"})
    fb.setupOS2(sTypoAscender=round(asc), sTypoDescender=round(d),
                usWinAscent=round(asc), usWinDescent=round(-d),
                sxHeight=P["xh"], sCapHeight=P["cap"], usWeightClass=550)
    fb.setupPost()
    path.parent.mkdir(parents=True, exist_ok=True)
    fb.save(str(path))


# ---------------------------------------------------------------------------
# The proof: every glyph large, then the UI's own sizes on its background,
# beside Inter, the face it replaces.

def proof(font_path: Path, out: Path):
    from PIL import Image, ImageDraw, ImageFont
    inter = ROOT / "resources" / "fonts" / "Inter-Regular.ttf"
    bg, fg, dim = (10, 10, 10), (232, 232, 232), (125, 129, 135)
    W_, H_ = 1500, 1180
    img = Image.new("RGB", (W_, H_), bg)
    d = ImageDraw.Draw(img)

    def face(path, size):
        return ImageFont.truetype(str(path), size)

    big = face(font_path, 78)
    rows = ["ABCDEFGHIJKLMNOPQRSTUVWXYZ", "abcdefghijklmnopqrstuvwxyz",
            "0123456789 .,:;!?'\"`-_=+*/\\|", "()[]{}<>^~#$%&@"]
    y = 20
    for r in rows:
        d.text((30, y), r, font=big, fill=fg)
        y += 100
    d.text((30, y + 10), "At 20 px, as the outliner draws it  (Formwright Sans | Inter)",
           font=face(font_path, 22), fill=dim)
    y += 60
    sample = ["Scene Collection", "BlackBody_Low", "Monster_Center_Crown",
              "MainbodyCenter_Mid", "Impasto paint layers for BlackBody_High",
              "Opened user.blend in 21.1 s", "Render Settings   Device: GPU (RTX)"]
    for i, s in enumerate(sample):
        d.text((50, y + i * 34), s, font=face(font_path, 20), fill=fg)
        d.text((780, y + i * 34), s, font=face(inter, 20), fill=fg)
    y += len(sample) * 34 + 30
    d.text((30, y), "Hamburgefonstiv 1234567890", font=face(font_path, 40), fill=fg)
    d.text((780, y), "Hamburgefonstiv 1234567890", font=face(inter, 40), fill=fg)
    out.parent.mkdir(parents=True, exist_ok=True)
    img.save(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--proof-only", action="store_true")
    ap.add_argument("--font", default=str(FONT_OUT))
    ap.add_argument("--proof", default=str(PROOF_OUT))
    args = ap.parse_args()
    if not args.proof_only:
        build_font(Path(args.font))
    proof(Path(args.font), Path(args.proof))
    print("wrote", args.font, "and", args.proof)


if __name__ == "__main__":
    main()
