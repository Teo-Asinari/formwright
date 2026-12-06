#!/usr/bin/env python3
"""Check preview-only voxel sizing, explicit bounded remesh and paint undo.

Run on an isolated Windows session opened on a disposable cube OBJ:
    verify_voxel_remesh_preservation.py AGENT_DIR SCREENSHOT_PREFIX
"""
import math
import sys

from formwright_agent import Formwright

app = Formwright(sys.argv[1])
prefix = sys.argv[2]


def state():
    return app.call('state')


def keys(*chords):
    app.call('keys', keys=list(chords))


def sculpt():
    return state()['sculpt']


def shot(name):
    app.call('screenshot', path=prefix + name + '.png')


app.call('set', values={'sculpt.voxel_default': True, 'shading': 'material',
                        'panel.properties': True, 'panel.tools': True,
                        'camera.yaw': 0.0, 'camera.pitch': 0.25,
                        'camera.distance': 3.0, 'camera.view_half': 0.35})
keys('y')
assert state()['mode'] == 'sculpt_voxel', state()['mode']
app.call('set', values={'sculpt.tool': 'paint', 'voxel_brush.radius': 0.09,
                        'voxel_brush.symmetry_x': False,
                        'voxel_paint.depth': 1.0,
                        'voxel_paint.roughness': 0.2,
                        'voxel_paint.metallic': 0.6,
                        'paint.color': [0.8, 0.1, 0.05]})
w, h = state()['screen']
# Camera framing shifts toward the unobscured view when shelves are open.
app.call('stroke', strokes=[{'points': [[w * .60, h * .48, 1.0],
                                        [w * .64, h * .52, 1.0]],
                             'duration': 0.3}])
original = sculpt()
assert original['paint_samples'] > 0, original
shot('painted')
keys('=')
preview = sculpt()
assert math.isclose(preview['active_voxel_size'], original['active_voxel_size'])
assert preview['revision'] == original['revision']
assert preview['paint_hash'] == original['paint_hash']
assert preview['remesh_voxel_size'] < original['active_voxel_size']
assert preview['remesh_preview']
# Exercise both directions without remeshing.
keys('-', '=')
assert sculpt()['revision'] == original['revision']
assert sculpt()['paint_hash'] == original['paint_hash']
# Explicitly ask for twice the density; a heavy estimate requires confirmation.
app.call('set', values={'sculpt.remesh_voxel_size': original['active_voxel_size'] / 2})
shot('preview')
keys('ctrl+r')
if math.isclose(sculpt()['active_voxel_size'], original['active_voxel_size']):
    assert any('confirm' in m.lower() for m in state()['messages'][-2:])
    keys('ctrl+r')
refined = sculpt()
assert math.isclose(refined['active_voxel_size'], original['active_voxel_size'] / 2, rel_tol=1e-5), refined
assert refined['paint_samples'] >= original['paint_samples']
assert math.isclose(refined['brush_min'], original['brush_min'] / 2, rel_tol=1e-5)
shot('refined')
keys('ctrl+z')
undone = sculpt()
assert math.isclose(undone['active_voxel_size'], original['active_voxel_size'])
assert undone['paint_hash'] == original['paint_hash']
assert undone['paint_samples'] == original['paint_samples']
assert math.isclose(undone['brush_min'], original['brush_min'])
keys('ctrl+shift+z')
assert sculpt()['paint_hash'] == refined['paint_hash']
assert math.isclose(sculpt()['brush_min'], refined['brush_min'])
# A clearly unsafe target is previewable, but neither button nor shortcut
# may perform it, even after a repeated key press.
app.call('set', values={'sculpt.remesh_voxel_size': refined['active_voxel_size'] / 16})
unsafe = sculpt()
keys('ctrl+r', 'ctrl+r')
refused = sculpt()
assert refused['revision'] == unsafe['revision']
assert refused['paint_hash'] == unsafe['paint_hash']
assert math.isclose(refused['active_voxel_size'], refined['active_voxel_size'])
assert any('refused' in m.lower() for m in state()['messages'][-3:])
shot('refused')
# The brush can reach the new grid's own minimum, not an old world-space floor.
app.call('set', values={'voxel_brush.radius': 1e-9})
radius = app.call('get', names=['voxel_brush.radius'])
assert math.isclose(radius['voxel_brush.radius'], refined['brush_min'], rel_tol=1e-5), radius
# Save the refined paint and verify that the stored voxel record reopens.
app.call('set', values={'sculpt.remesh_voxel_size': refined['active_voxel_size']})
keys('ctrl+s')
project = state()['project']
assert project.lower().endswith('.andcc'), project
app.call('open', path=project, force=True)
if state()['mode'] == 'object':
    keys('y')
reopened = sculpt()
assert math.isclose(reopened['active_voxel_size'], refined['active_voxel_size'], rel_tol=1e-5), reopened
assert reopened['paint_hash'] == refined['paint_hash'], (reopened, refined)
app.call('set', values={'shading': 'material', 'camera.yaw': 0.0,
                        'camera.pitch': 0.25, 'camera.distance': 3.0,
                        'camera.view_half': 0.35})
shot('reopened')
# Actual sculpt and paint strokes must work at the reduced minimum.
app.call('set', values={'sculpt.tool': 'brush', 'voxel_brush.radius': 1e-9,
                        'voxel_brush.strength': 0.8})
prior = sculpt()
app.call('stroke', strokes=[{'points': [[w * .60, h * .48, 1.0],
                                        [w * .61, h * .48, 1.0]],
                             'duration': 0.2}])
assert sculpt()['revision'] > prior['revision'], (prior, sculpt())
app.call('set', values={'sculpt.tool': 'paint', 'paint.color': [0.05, 0.1, 0.9]})
prior = sculpt()
app.call('stroke', strokes=[{'points': [[w * .60, h * .48, 1.0],
                                        [w * .61, h * .48, 1.0]],
                             'duration': 0.2}])
assert sculpt()['paint_hash'] != prior['paint_hash']
shot('fine-strokes')
print('minimum brush:', radius, flush=True)
print('PASS: sizing is preview-only; explicit remesh preserves paint, undo/redo '
      'restores exact paint and spacing, unsafe work is refused, brush bounds follow the grid', flush=True)
