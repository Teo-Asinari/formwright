#!/usr/bin/env python3
"""Check transformed and parented sculpt commit placement on a disposable app.

Usage: verify_sculpt_commit_placement.py AGENT_DIR
Requires a fresh scene containing Seamed Cylinder (the strict UV test fixture).
Creates a collection and a sibling; never run against a user's working scene.
"""
import math
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402
app = Formwright(sys.argv[1])


def state():
    return app.call('state', timeout=30)


def keys(*chords):
    app.call('keys', keys=list(chords))


def objects():
    return {o['name']: o for o in state()['objects']}


def click(rect):
    x, y, w, h = rect
    scale = state()['ui_scale']
    app.call('mouse', actions=[{'click': [(x + w / 2) * scale,
                                         (y + h / 2) * scale], 'button': 'left'}])


def near(a, b):
    assert a['corners'] == b['corners'], (a, b)
    for field in ('centroid', 'low', 'high'):
        assert math.dist(a[field], b[field]) < 1e-4, (field, a[field], b[field])


app.call('set', values={'shading': 'solid', 'panel.world_editor': False,
                        'panel.outliner': True, 'panel.properties': True})
if state()['mode'] == 'uv':
    keys('tab')
app.call('select', objects=['Seamed Cylinder'])
existing = set(objects())
click(next(c['rect'] for c in state()['workspace']['controls'] if c['label'] == 'New Collection'))
parent = next(name for name in objects() if name not in existing)
rows = {r['name']: r for r in state()['workspace']['outliner_rows']}
a, b = rows['Seamed Cylinder']['rect'], rows[parent]['rect']
scale = state()['ui_scale']
app.call('mouse', actions=[{'drag': [[(a[0] + 90) * scale, (a[1] + a[3] / 2) * scale],
                                    [(b[0] + 90) * scale, (b[1] + b[3] / 2) * scale]],
                            'button': 'left', 'steps': 8}])
assert objects()['Seamed Cylinder']['parent'] == objects()[parent]['index']
app.call('select', objects=[parent])
keys('r', 'z', '3', '0', 'enter', 's', '2', 'enter', 'g', 'x', '2', 'enter')
app.call('select', objects=['Seamed Cylinder'])
keys('r', 'y', '3', '5', 'enter', 's', 'x', '1', '.', '7', 'enter',
     'g', 'y', '1', 'enter', 'shift+d')
sibling = next(name for name in objects() if name not in existing and name != parent)
keys('g', 'x', '3', 'enter')
app.call('select', objects=['Seamed Cylinder'])
keys('kp_period')
initial = objects()['Seamed Cylinder']['world_geometry']
sibling_before = objects()[sibling]['world_origin']
keys('y', 'q', 'q', 'q')  # Surface sculpt, topology off for this placement test.
app.call('set', values={'surface_brush.mode': 'Grab', 'surface_brush.radius': .35,
                        'surface_brush.strength': 1, 'panel.outliner': False,
                        'panel.properties': False})
s = state()
w, h = s['screen']
old_hash = objects()['Seamed Cylinder']['surface_hash']
app.call('stroke', protect=False, strokes=[{'points': [[w * .5, h * .5, 1],
                                                       [w * .58, h * .46, 1]],
                                           'duration': .35}])
live = objects()['Seamed Cylinder']
assert live['surface_hash'] != old_hash, 'stroke missed the mesh'
expected = live['world_geometry']
assert math.dist(expected['centroid'], initial['centroid']) > 1e-5
keys('y')
near(objects()['Seamed Cylinder']['world_geometry'], expected)
assert math.dist(objects()[sibling]['world_origin'], sibling_before) < 1e-4
print('PASS: asymmetric sculpt exits without shifting transformed mesh or sibling', flush=True)
keys('ctrl+z')
near(objects()['Seamed Cylinder']['world_geometry'], initial)
keys('ctrl+shift+z')
near(objects()['Seamed Cylinder']['world_geometry'], expected)
assert math.dist(objects()[sibling]['world_origin'], sibling_before) < 1e-4
print('PASS: one-step sculpt undo/redo preserves geometry and hierarchy placement', flush=True)
keys('y', 'y')
keys('ctrl+z')
near(objects()['Seamed Cylinder']['world_geometry'], initial)
keys('ctrl+shift+z')
near(objects()['Seamed Cylinder']['world_geometry'], expected)
print('PASS: empty sculpt re-entry preserves the atomic undo group', flush=True)
keys('ctrl+s')
project = state()['project']
assert project.endswith('.andcc'), state()['messages'][-5:]
app.call('open', path=project, force=True)
app.call('select', objects=['Seamed Cylinder'])
near(objects()['Seamed Cylinder']['world_geometry'], expected)
assert math.dist(objects()[sibling]['world_origin'], sibling_before) < 1e-4
print('PASS: sculpt placement survives save/reopen', flush=True)
# Voxel conversion/brush commit has the same world-to-local pivot contract.
voxel_before = objects()['Seamed Cylinder']['world_geometry']
keys('kp_period', 'y', 'd')
assert state()['mode'] == 'sculpt_voxel'
s = state()
w, h = s['screen']
app.call('stroke', protect=False, strokes=[{'points': [[w * .5, h * .5, 1],
                                                       [w * .52, h * .5, 1]],
                                           'duration': .12}])
voxel_live = objects()['Seamed Cylinder']['world_geometry']
keys('y')
near(objects()['Seamed Cylinder']['world_geometry'], voxel_live)
assert math.dist(objects()[sibling]['world_origin'], sibling_before) < 1e-4
keys('ctrl+z')
near(objects()['Seamed Cylinder']['world_geometry'], voxel_before)
keys('ctrl+shift+z')
near(objects()['Seamed Cylinder']['world_geometry'], voxel_live)
print('PASS: voxel sculpt commit and undo/redo preserve transformed placement', flush=True)
