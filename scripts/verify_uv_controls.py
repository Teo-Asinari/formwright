#!/usr/bin/env python3
"""Check UV group transforms and handle artwork on an isolated Cut Cube.

Usage: verify_uv_controls.py AGENT_DIR [SCREENSHOT_PREFIX]
Never use a working user session. Does not save geometry.
"""
import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
prefix = sys.argv[2] if len(sys.argv) > 2 else '/tmp/formwright-uv-controls'


def state():
    return app.call('state', timeout=30)


def uv():
    return state()['uv']


def keys(*chords):
    app.call('keys', keys=list(chords))


def mouse(kind, point, mods=''):
    scale = state()['ui_scale']
    app.call('mouse', actions=[{kind: [v * scale for v in point],
                                'button': 'left', 'mods': mods}])


def close(a, b, eps=2e-5):
    assert math.isclose(a, b, abs_tol=eps), (a, b)


def undo_to(before):
    keys('ctrl+z')
    assert uv()['mapping_hash'] == before['mapping_hash']
    assert uv()['geometry_hash'] == before['geometry_hash']
    keys('a')


def screenshot(suffix):
    path = str(Path(prefix + suffix + '.png').resolve())
    app.call('screenshot', path='\\\\wsl.localhost\\Ubuntu' + path.replace('/', '\\'))


app.call('set', values={'shading': 'solid', 'panel.world_editor': False,
                        'panel.tools': False, 'panel.outliner': False,
                        'panel.properties': False})
app.call('select', objects=['Cut Cube'])
keys('escape')
if not uv()['active']:
    keys('tab')
keys('alt+u')
assert uv()['islands'] >= 2
if uv()['atlas'] != 'large':
    keys('i')
keys('alt+a')
x, y, w, h = uv()['rect']
# The deterministic cube atlas has two small charts at its upper left.
for u, v in ((.2, .05), (.2, .15), (.2, .4), (.2, .8)):
    mouse('click', (x + u * w, y + v * h), 'shift')
    if uv()['selection_count'] >= 2:
        break
for row in range(1, 10):
    if uv()['selection_count'] >= 2:
        break
    for col in range(1, 10):
        point = (x + col * w / 10, y + row * h / 10)
        count = uv()['selection_count']
        mouse('click', point, 'shift')
        if uv()['selection_count'] < count:
            mouse('click', point, 'shift')
        if uv()['selection_count'] >= 2:
            break
    if uv()['selection_count'] >= 2:
        break
assert uv()['selection_count'] >= 2
screenshot('-multi')
keys('a')
assert uv()['selection_count'] == uv()['islands']
screenshot('-handles')
original_objects = state()['objects']

before = uv()
cx, cy = before['gizmo_center']
mouse('down', (cx, cy))
mouse('move', (cx + 12, cy + 8))
after = uv()
close(after['selection_uv_center'][0] - before['selection_uv_center'][0],
      12 / before['rect'][2], 2 / before['rect'][2])
close(after['selection_uv_center'][1] - before['selection_uv_center'][1],
      -8 / before['rect'][2], 2 / before['rect'][2])
screenshot('-drag')
mouse('up', (cx + 12, cy + 8))
undo_to(before)
print('PASS: handle drag follows the click position without jumping', flush=True)

before = uv()
keys('g', 'x', '0', '.', '1', 'enter')
after = uv()
close(after['selection_uv_center'][0] - before['selection_uv_center'][0], .1)
close(after['selection_uv_center'][1], before['selection_uv_center'][1])
assert after['geometry_hash'] == before['geometry_hash']
undo_to(before)
keys('ctrl+shift+z')
assert uv()['mapping_hash'] == after['mapping_hash']
keys('ctrl+z', 'a')
print('PASS: multi-selection, exact U translation, one-step undo/redo', flush=True)

before = uv()
keys('s', 'y', '2', 'enter')
after = uv()
a, b = before['selection_uv_bounds'], after['selection_uv_bounds']
close(b[2] - b[0], a[2] - a[0])
close(b[3] - b[1], 2 * (a[3] - a[1]))
undo_to(before)
before = uv()
keys('r', '9', '0', 'enter')
after = uv()
a, b = before['selection_uv_bounds'], after['selection_uv_bounds']
close(b[2] - b[0], a[3] - a[1])
close(b[3] - b[1], a[2] - a[0])
for i in (0, 1):
    close(after['selection_uv_center'][i], before['selection_uv_center'][i])
undo_to(before)
print('PASS: constrained V scale and numeric 90-degree group rotation', flush=True)

before = uv()
keys('s', '3', 'escape')
assert uv()['mapping_hash'] == before['mapping_hash']
keys('g', 'v', '0', '.', '2', 'ctrl+z')
assert uv()['mapping_hash'] == before['mapping_hash']
assert uv()['transform'] == 0
print('PASS: Escape and Ctrl+Z cancel the complete group gesture', flush=True)

# Compare the same pointer motion with and without precision; test snapping.
cx, cy = uv()['gizmo_center']
start, end = (cx + 55, cy + 55), (cx + 81, cy + 63)
mouse('move', start)
keys('g')
mouse('move', end)
normal = [a - b for a, b in zip(uv()['selection_uv_center'], before['selection_uv_center'])]
keys('escape')
mouse('move', start)
keys('g')
mouse('move', end, 'shift')
precise = [a - b for a, b in zip(uv()['selection_uv_center'], before['selection_uv_center'])]
assert max(map(abs, normal)) > 1e-5
for a, b in zip(normal, precise):
    close(a, b * 10)
keys('escape')
mouse('move', start)
keys('g', 'x')
mouse('move', end, 'ctrl')
delta = uv()['selection_uv_center'][0] - before['selection_uv_center'][0]
close(delta * 100, round(delta * 100), 1e-3)
keys('escape')
assert uv()['mapping_hash'] == before['mapping_hash']
assert state()['objects'] == original_objects
print('PASS: Shift precision, Ctrl snap, object transforms remain intact', flush=True)
