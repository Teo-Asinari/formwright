#!/usr/bin/env python3
"""Verify new stamp/material controls on a disposable selected-cube session.

Usage: verify_voxel_stamp_materials.py AGENT_DIR SCREENSHOT_PREFIX
Captures a library stamp, paints live geometry, checks cancel/undo/redo, and
screenshots the sphere menu. Use an isolated application/settings directory;
this creates a persistent stamp. Never point it at a working user scene.
"""
import sys
from formwright_agent import Formwright

app = Formwright(sys.argv[1])
prefix = sys.argv[2]


def state():
    return app.call('state', timeout=30)


def keys(*chords):
    app.call('keys', keys=list(chords))


def click(control):
    x, y, w, h = control['rect']
    scale = state()['ui_scale']
    app.call('mouse', actions=[{'click': [(x + w / 2) * scale,
                                         (y + h / 2) * scale],
                                'button': 'left'}])


def find_material():
    for attempt in range(20):
        controls = state()['workspace']['controls']
        found = next((c for c in controls if c['label'].startswith('Material:')), None)
        if found:
            return found
        w, h = state()['screen']
        app.call('mouse', actions=[{'wheel': [w - 170, h * .6], 'amount': -2}])
    raise AssertionError('material chooser unavailable after scrolling Tool panel')


assert state()['mode'] == 'object'
app.call('set', values={'panel.properties': True, 'panel.world_editor': False,
                        'camera.target': [0, 0, 0], 'camera.yaw': 0,
                        'camera.pitch': 0, 'camera.distance': 3,
                        'shading': 'material'})
keys('y')
assert state()['mode'] == 'sculpt_voxel'
app.call('set', values={'sculpt.remesh_voxel_size': .05})
keys('ctrl+r', 'ctrl+r')
app.call('set', values={'sculpt.tool': 'stamp', 'sculpt.stamp_live_edit': True,
                        'voxel_brush.symmetry_x': False,
                        'voxel_brush.symmetry_y': False,
                        'voxel_brush.symmetry_z': False})
assert any(c['label'] == 'Save sculpt as stamp'
           for c in state()['workspace']['controls'])
# Material selection is visible even before enabling material sculpting.
find_material()
app.call('set', values={'sculpt.save_stamp': True})
asset = app.call('get', names=['sculpt.stamp_asset'])['sculpt.stamp_asset']
assert asset != 'primitive', asset
app.call('set', values={'paint.material': 'Gold'})
assert app.call('get', names=['voxel_paint.clay'])['voxel_paint.clay'] is True
before = state()['sculpt']
assert before['paint_samples'] == 0
app.call('set', values={'panel.properties': False, 'panel.outliner': False})
w, h = state()['screen']


def stamp():
    app.call('stroke', strokes=[{'points': [[w * .49, h * .5, 1],
                                           [w * .52, h * .5, 1]],
                                'duration': .2}])


stamp()
live = state()['sculpt']
assert live['paint_samples'] > 0, live
keys('esc')
assert state()['sculpt']['paint_hash'] == before['paint_hash']
stamp()
keys('enter')
applied = state()['sculpt']
assert applied['paint_samples'] > 0
keys('ctrl+z')
assert state()['sculpt']['paint_hash'] == before['paint_hash']
keys('ctrl+shift+z')
assert state()['sculpt']['paint_hash'] == applied['paint_hash']
app.call('screenshot', path=prefix + 'stamp.png')
app.call('set', values={'panel.properties': True})
# The scrollable material menu uses larger rows for shaded previews.
material = find_material()
click(material)
app.call('wait', frames=2)
app.call('screenshot', path=prefix + 'materials.png')
keys('esc')
print('stamp material capture/live/cancel/undo/redo/menu checks passed:', asset)
