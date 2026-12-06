#!/usr/bin/env python3
"""Check strict unwrap, explicit alternatives, and panel dividers.

Run on an isolated app with the fixture written by
    dcc_uv_strict_tests /tmp/strict.andmesh
Usage: verify_strict_uv_and_panels.py AGENT_DIR
"""
import math
import sys
import time
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402
app = Formwright(sys.argv[1])


def state():
    return app.call('state', timeout=30)


def keys(*chords):
    app.call('keys', keys=list(chords))


def control(label):
    return next(c for c in state()['workspace']['controls'] if c['label'] == label)


def mouse(kind, points):
    scale = state()['ui_scale']
    value = [[x * scale, y * scale] for x, y in points] if kind == 'drag' else [v * scale for v in points]
    app.call('mouse', actions=[{kind: value, 'button': 'left', 'steps': 8}])


def finished():
    deadline = time.monotonic() + 30
    while state()['uv']['unwrapping']:
        assert time.monotonic() < deadline, 'unwrap did not finish'
        app.call('wait', frames=3)
    return state()


app.call('set', values={'shading': 'solid', 'panel.world_editor': False,
                        'panel.outliner': True, 'panel.properties': True,
                        'panel.tools': True})
app.call('select', objects=['Seamed Cylinder'])
keys('tab')
for label in ('Unwrap Along Seams', 'Smart UV Project', 'Auto Chart Unwrap'):
    assert control(label)['enabled']
commands = app.call('commands')
assert 'Unwrap Along Marked Seams' in str(commands) and 'Smart UV Project' in str(commands)
before = state()
marks = before['uv']['seam_marks']
assert marks > 0
keys('u')
after = finished()
assert after['uv']['islands'] == 1, after['messages'][-5:]
assert after['uv']['seam_marks'] == marks
keys('ctrl+z')
assert state()['uv']['mapping_hash'] == before['uv']['mapping_hash']
keys('ctrl+shift+z')
assert state()['uv']['mapping_hash'] == after['uv']['mapping_hash']
print('PASS: visible strict option, slit-cylinder unwrap, seam retention and undo/redo', flush=True)
for label, field, delta in [('Resize Outliner', 'outliner_width', 70),
                             ('Resize Tool Shelf', 'shelf_width', 45)]:
    prior = state()
    x, y, w, h = control(label)['rect']
    start = (x + w / 2, y + h * .4)
    direction = 1 if x < prior['screen'][0] / prior['ui_scale'] / 2 else -1
    mouse('drag', [start, (start[0] + delta * direction, start[1])])
    changed = state()
    assert math.isclose(changed['workspace'][field], prior['workspace'][field] + delta, abs_tol=2)
    assert changed['camera'] == prior['camera']
    assert changed['uv']['mapping_hash'] == prior['uv']['mapping_hash']
    assert changed['uv']['rect'][0] != prior['uv']['rect'][0] or changed['uv']['rect'][2] != prior['uv']['rect'][2]
    x, y, w, h = control(label)['rect']
    start = (x + w / 2, y + h * .4)
    mouse('down', start)
    mouse('move', (start[0] + 25 * direction, start[1]))
    keys('escape')
    mouse('up', (start[0] + 25 * direction, start[1]))
    assert state()['workspace'][field] == changed['workspace'][field]
    print('PASS:', label, 'drag, atlas layout, input isolation and Escape cancel', flush=True)
# Clear removes both seams and layout. Strict must fail, without auto cuts.
x, y, w, h = control('Clear UVs')['rect']
mouse('click', (x + w / 2, y + h / 2))
empty = state()['uv']
keys('u')
failed = finished()
assert failed['uv']['mapping_hash'] == empty['mapping_hash']
assert any('disk-shaped' in m for m in failed['messages'])
keys('alt+u')
assert state()['uv']['islands'] > 0
print('PASS: insufficient seams fail without mutation; Smart UV Project stays available', flush=True)
