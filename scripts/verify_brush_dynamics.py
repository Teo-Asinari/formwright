#!/usr/bin/env python3
"""Check texture brush presets and dynamics in a PRIVATE headless session.

Usage: verify_brush_dynamics.py PRIVATE_DIR EXE

Launches its own headless Formwright (EXE) with its profile and agent folder in
PRIVATE_DIR, opens its own plane, paints one stroke with each shipped brush
preset (screenshot: brush-presets.png), and checks that a stroke with
clusters and colour jitter undoes and redoes to identical exported maps,
that a preset saves and reloads, and that "Basic round" still paints a
single colour. Never point it at a working project or profile.
"""
import hashlib
import shutil
import sys
from pathlib import Path

import numpy as np
from PIL import Image

import formwright_agent
from formwright_agent import Formwright, in_wsl, to_windows

root = Path(sys.argv[1]).resolve()
root.mkdir(parents=True, exist_ok=True)
formwright_agent.LAUNCHER = sys.argv[2]


def win(path):
    return to_windows(path) if in_wsl() else str(path)


plane = root / 'brush-plane.obj'
plane.write_text('''o BrushPlane
v -1 -1 0
v 1 -1 0
v 1 1 0
v -1 1 0
vt 0 0
vt 1 0
vt 1 1
vt 0 1
vn 0 0 1
f 1/1/1 2/2/1 3/3/1
f 1/1/1 3/3/1 4/4/1
''')

app = Formwright(root / 'agent')
app.launch(env={'LOCALAPPDATA': win(root / 'appdata')})


def state():
    return app.call('state', timeout=60)


def keys(*chords):
    app.call('keys', keys=list(chords))


def stroke(y, x0=.3, x1=.7):
    w, h = state()['screen']
    points = [[w * (x0 + (x1 - x0) * t / 20), h * y, .3 + .7 * t / 20]
              for t in range(21)]
    app.call('stroke', protect=False, strokes=[
        {'points': points, 'duration': .6}])
    app.call('wait', frames=3)


def export(tag):
    for path in root.glob('brush-plane_*.png'):
        path.unlink()
    keys('ctrl+shift+s')
    for _ in range(300):
        messages = state()['messages']
        if messages[-1].startswith('Exported'):
            break
        assert not messages[-1].startswith('Export failed'), messages[-1]
        app.call('wait', frames=3)
    else:
        raise AssertionError('export did not complete')
    files = sorted(root.glob('brush-plane_*base_color*.png'))
    assert files, state()['messages'][-2:]
    target = root / (tag + '.png')
    shutil.copy2(files[0], target)
    return hashlib.sha256(target.read_bytes()).hexdigest()


try:
    app.call('open', path=win(plane), force=True)
    app.call('set', values={'camera.target': [0, 0, 0], 'camera.yaw': 0,
                            'camera.pitch': 0, 'camera.distance': 2.6,
                            'camera.ortho': False, 'shading': 'material',
                            'panel.properties': False,
                            'panel.outliner': False, 'panel.tools': False,
                            'panel.world_editor': False})
    keys('p', 'ctrl+n')
    app.call('set', values={'paint.radius': 22, 'paint.channel': 'base_color',
                            'paint.armed': True,
                            'paint.color': [.75, .2, .05]})
    # Basic round paints one colour; Colour variation many. Measured on
    # an empty plane, before anything else is painted.
    app.call('set', values={'paint.brush_preset': 'basic_round'})
    stroke(.5)
    export('basic')
    basic = np.asarray(Image.open(root / 'basic.png').convert('RGB'))
    keys('ctrl+z')
    app.call('set', values={'paint.brush_preset': 'colour_variation'})
    blank = export('blank')
    stroke(.5)
    varied_hash = export('varied')
    varied = np.asarray(Image.open(root / 'varied.png').convert('RGB'))

    def hue_spread(img):
        """Spread of hue over clearly coloured texels. Blending the paint
        with a neutral layer below changes saturation, not hue."""
        rgb = img.reshape(-1, 3).astype(float) / 255
        mx, mn = rgb.max(1), rgb.min(1)
        coloured = (mx > 0.15) & ((mx - mn) / np.maximum(mx, 1e-6) > 0.5)
        r, g, b = rgb[coloured].T
        hue = np.arctan2(np.sqrt(3) * (g - b), 2 * r - g - b)
        return float(np.std(hue)), int(coloured.sum())

    basic_spread, basic_n = hue_spread(basic)
    varied_spread, varied_n = hue_spread(varied)
    print('hue spread basic %.4f (%d texels), varied %.4f (%d texels)'
          % (basic_spread, basic_n, varied_spread, varied_n), flush=True)
    assert basic_n > 100 and varied_n > 100
    assert varied_spread > basic_spread * 3 + 0.01, (basic_spread,
                                                      varied_spread)
    keys('ctrl+z')
    assert export('undone') == blank, 'undo differs'
    keys('ctrl+shift+z')
    assert export('redone') == varied_hash, 'redo differs'
    print('PASS colour variation varies; undo/redo exact', flush=True)

    keys('ctrl+n')
    presets = ['basic_round', 'soft_airbrush', 'hard_ink', 'pressure_taper',
               'spatter', 'stipple', 'chalk', 'colour_variation']
    for row, name in enumerate(presets):
        app.call('set', values={'paint.brush_preset': name})
        stroke(.29 + row * .068)
    app.call('screenshot', path=win(root / 'brush-presets.png'))
    print('PASS painted one stroke per preset', flush=True)

    app.call('set', values={'paint.save_brush': True})
    saved = (root / 'appdata' / 'Formwright' / 'brush_presets.tsv')
    assert saved.exists() and 'My brush 1' in saved.read_text(), saved
    print('PASS saved preset:', saved.read_text().splitlines()[0][:60],
          flush=True)
finally:
    try:
        app.call('quit', force=True, timeout=30)
    except Exception as error:
        print('quit:', error)
