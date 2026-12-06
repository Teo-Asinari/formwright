#!/usr/bin/env python3
"""Verify surface/deep voxel painting on a disposable cube session.

Usage: verify_voxel_surface_paint.py AGENT_DIR SCREENSHOT_PREFIX
Requires a fresh selected cube. Paints, undoes/redoes, saves, and reopens;
never run against a user's working scene. Prefix is a native screenshot path.
"""
import sys

from formwright_agent import Formwright

app = Formwright(sys.argv[1])
prefix = sys.argv[2]


def state():
    return app.call('state')


def keys(*chords):
    app.call('keys', keys=list(chords))


def camera():
    app.call('set', values={'camera.target': [0, 0, 0], 'camera.yaw': 0,
                            'camera.pitch': 0, 'camera.distance': 3,
                            'camera.ortho': False, 'shading': 'material',
                            'panel.outliner': False, 'panel.properties': False,
                            'panel.tools': False, 'panel.world_editor': False})
    app.call('wait', frames=8)


def stroke():
    w, h = state()['screen']
    app.call('stroke', strokes=[{'points': [[w * .47, h * .5, 1],
                                           [w * .53, h * .5, 1]],
                                'duration': .3}])


camera()
assert state()['mode'] == 'object'
selected = [o['name'] for o in state()['objects'] if o['selected']]
assert len(selected) == 1, selected
keys('y')
initial = state()
assert initial['mode'] == 'sculpt_voxel'
assert initial['sculpt']['paint_samples'] == 0
assert app.call('get', names=['voxel_paint.surface_only'])[
    'voxel_paint.surface_only'] is True
voxel = initial['sculpt']['active_voxel_size']
app.call('set', values={'sculpt.tool': 'paint', 'voxel_brush.radius': voxel * 16,
                        'voxel_brush.strength': 1,
                        'voxel_brush.symmetry_x': False,
                        'voxel_brush.symmetry_y': False,
                        'voxel_brush.symmetry_z': False,
                        'paint.color': [.9, .03, .02], 'voxel_paint.depth': 2})
stroke()
surface = state()['sculpt']
assert surface['paint_samples'] > 0, surface
assert surface['revision'] == initial['sculpt']['revision']
app.call('screenshot', path=prefix + 'surface.png')
keys('ctrl+z')
assert state()['sculpt']['paint_samples'] == 0
keys('ctrl+shift+z')
assert state()['sculpt']['paint_hash'] == surface['paint_hash']
keys('ctrl+z')
app.call('set', values={'voxel_paint.surface_only': False})
stroke()
deep = state()['sculpt']
assert deep['paint_samples'] > surface['paint_samples'] * 2, (surface, deep)
assert deep['revision'] == surface['revision']
app.call('screenshot', path=prefix + 'deep.png')
keys('ctrl+z')
assert state()['sculpt']['paint_samples'] == 0
app.call('set', values={'voxel_paint.surface_only': True})
stroke()
assert state()['sculpt']['paint_hash'] == surface['paint_hash']

# The panel exposes penetration only when Surface only is disabled.
app.call('set', values={'panel.properties': True})
controls = state()['workspace']['controls']
assert any(c['label'] == 'Surface only' for c in controls), controls
assert not any(c['label'] == 'Depth (brush radii)' for c in controls)
app.call('set', values={'voxel_paint.surface_only': False})
assert any(c['label'] == 'Depth (brush radii)'
           for c in state()['workspace']['controls'])
app.call('set', values={'voxel_paint.surface_only': True})
keys('y', 'y')
assert state()['sculpt']['paint_hash'] == surface['paint_hash']
keys('y', 'ctrl+s')
project = state()['project']
assert project.lower().endswith('.andcc'), project
app.call('open', path=project, force=True)
app.call('select', objects=selected)
keys('y')
assert state()['sculpt']['paint_hash'] == surface['paint_hash']
camera()
app.call('screenshot', path=prefix + 'reopened.png')
print('surface:', surface, '\ndeep:', deep)
print('PASS: surface paint, deep opt-in, panel, undo/redo, re-entry, save/reopen')
