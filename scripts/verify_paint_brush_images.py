#!/usr/bin/env python3
"""Check brush-image normal/height output in a PRIVATE hidden Windows session.

Usage: verify_paint_brush_images.py AGENT_DIR PRIVATE_FIXTURE_DIR
Creates and opens its own OBJ/images/project, exports maps, checks undo/redo and
reopen. The caller must verify this is its own disposable agent process.
"""
import hashlib
import json
import math
import shutil
import sys
from pathlib import Path

import numpy as np
from PIL import Image
from formwright_agent import Formwright, in_wsl, to_windows

app = Formwright(sys.argv[1])
root = Path(sys.argv[2])
root.mkdir(parents=True, exist_ok=True)
plane = root / 'alpha-plane.obj'
plane.write_text('''o AlphaPlane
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
u, v = np.meshgrid((np.arange(64) + .5) / 64, (np.arange(32) + .5) / 32)
profile = np.sin(math.pi * u) ** 2 * np.sin(math.pi * v) ** 2 * (.3 + .7 * u)
height_path = root / 'height16.png'
Image.fromarray(np.round(profile * 65535).astype(np.uint16)).save(height_path)
normal_path = root / 'normal.png'
normal_map = np.zeros((32, 64, 4), dtype=np.uint8)
normal_map[:, :, :] = [180, 128, 244, 255]
Image.fromarray(normal_map).save(normal_path)
alpha_path = root / 'transparent-profile.png'
alpha_image = np.full((32, 64, 4), 255, dtype=np.uint8)
alpha_image[:, :, 3] = np.round(profile * 255).astype(np.uint8)
Image.fromarray(alpha_image).save(alpha_path)


def win(path):
    return to_windows(path) if in_wsl() else str(path)


def keys(*chords):
    app.call('keys', keys=list(chords))


def state():
    return app.call('state')


def export(tag):
    for path in root.glob('alpha-plane_*.png'):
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
    target = root / tag
    target.mkdir(exist_ok=True)
    files = list(root.glob('alpha-plane_*.png'))
    assert files, messages[-1]
    for path in files:
        shutil.copy2(path, target / path.name)
    return {path.name: hashlib.sha256(path.read_bytes()).hexdigest()
            for path in files}


def channel(files, name):
    return next((key for key in files if key.endswith('_' + name + '.png')), None)


def stroke():
    w, h = state()['screen']
    app.call('stroke', protect=False, strokes=[
        {'points': [[w * .48, h * .48, 1], [w * .52, h * .52, 1]],
         'duration': .25}])
    assert state()['paint_timing']['landed'], state()['messages'][-5:]


app.call('open', path=win(plane), force=True)
app.call('set', values={'camera.target': [0, 0, 0], 'camera.yaw': 0,
                        'camera.pitch': 0, 'camera.distance': 3,
                        'camera.ortho': False, 'shading': 'material',
                        'panel.properties': False, 'panel.outliner': False,
                        'panel.tools': False, 'panel.world_editor': False})
keys('p', 'ctrl+n')
app.call('set', values={'paint.radius': 90, 'paint.opacity': .8,
                        'paint.hardness': .8, 'paint.channel': 'base_color',
                        'paint.color': [.8, .08, .03], 'paint.armed': True,
                        'paint.alpha_file': win(height_path),
                        'paint.image_usage': 'normal_and_height',
                        'paint.image_channel': 'grayscale'})
# Prime the stroke's texture allocations before recording neutral exports.
stroke()
keys('ctrl+z')
blank = export('blank')
results = {}
for name, settings in [
    ('relief', {'paint.image_usage': 'normal_and_height', 'paint.profile_invert': False}),
    ('inverted', {'paint.profile_invert': True}),
    ('rotated', {'paint.profile_invert': False, 'paint.image_rotation': 90}),
    ('alpha-channel', {'paint.alpha_file': win(alpha_path),
                       'paint.image_channel': 'alpha_channel', 'paint.image_rotation': 0}),
    ('direct-normal', {'paint.alpha_file': win(normal_path),
                       'paint.image_usage': 'normal_map', 'paint.image_channel': 'grayscale'}),
    ('view-stencil', {'paint.stencil_file': win(height_path),
                      'paint.image_usage': 'normal_and_height',
                      'paint.image_scale_x': .4, 'paint.image_scale_y': .4}),
]:
    app.call('set', values=settings)
    stroke()
    painted = export(name)
    assert channel(painted, 'normal') is not None, name
    assert painted[channel(painted, 'normal')] != blank.get(channel(painted, 'normal')), name
    if name != 'direct-normal':
        assert channel(painted, 'height') is not None, name
        assert painted[channel(painted, 'height')] != blank.get(channel(painted, 'height')), name
    for untouched in ('roughness', 'metallic', 'subsurface'):
        key = channel(painted, untouched)
        assert key == channel(blank, untouched) and painted.get(key) == blank.get(key), (name, 'unarmed channel changed', key)
    normal = np.asarray(Image.open(root / name / channel(painted, 'normal')))
    assert np.ptp(normal[:, :, :2]) > 5, (name, 'normal detail missing')
    keys('ctrl+z')
    assert export(name + '-undo') == blank, (name, 'undo differs')
    keys('ctrl+shift+z')
    assert export(name + '-redo') == painted, (name, 'redo differs')
    results[name] = painted
    keys('ctrl+z')
    print('PASS', name, flush=True)
assert results['relief'] != results['inverted']
assert results['relief'] != results['rotated']
# Turning image usage off and clearing the image must recover the same ordinary
# round-brush output, with exactly the same armed channels and values.
app.call('set', values={'paint.image_projection': 'brush_footprint',
                        'paint.image_enabled': False})
stroke()
disabled = export('disabled')
keys('ctrl+z')
keys('alt+a')
app.call('set', values={'paint.image_enabled': True})
stroke()
cleared = export('cleared')
assert disabled.keys() == cleared.keys(), 'clearing alpha changed exported channels'
# Separate real-time replays can partition dabs differently between frames;
# RGBA8 rounding may differ slightly. Exact restoration is checked above on
# each stroke's own undo/redo, independent of replay scheduling.
for filename in disabled:
    a = np.asarray(Image.open(root / 'disabled' / filename)).astype(int)
    b = np.asarray(Image.open(root / 'cleared' / filename)).astype(int)
    assert np.max(np.abs(a - b)) <= 4, ('alpha still affects ordinary brush', filename)
keys('ctrl+z')
app.call('set', values={'paint.alpha_file': win(height_path),
                        'paint.image_usage': 'normal_and_height',
                        'paint.image_channel': 'grayscale'})
stroke()
final = export('final')
keys('ctrl+s')
app.call('open', path=win(root / 'alpha-plane.andcc'), force=True)
if not state()['mode'].startswith('paint'):
    keys('p')
assert export('reopened') == final, 'saved normal/height maps changed on reopen'
app.call('screenshot', path=win(root / 'relief.png'))
(root / 'results.json').write_text(json.dumps(results, indent=2))
print('PASS brush image exports, unarmed channels, undo/redo and reopen', flush=True)
