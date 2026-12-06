#!/usr/bin/env python3
"""Check voxel Paint brush images and custom relief in a PRIVATE session.

Usage: verify_voxel_relief.py PRIVATE_DIR EXE

Launches its own headless Formwright (EXE, a validation build) with its
profile (LOCALAPPDATA) and agent folder inside PRIVATE_DIR, writes its own
cube OBJ and height image there, and checks:

- a relief stroke changes the relief only: not the shape, not the paint;
- inverted relief and erase change it, and undo/redo restore it exactly;
- image coverage limits armed-channel paint to the image;
- committing (Tab) keeps the relief as a scene layer, which survives save and
  reopen, and re-entering voxel sculpt restores the identical relief.

Never point it at a working user project or profile.
"""
import json
import math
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


cube = root / 'relief-cube.obj'
corners = [(x, y, z) for x in (-.5, .5) for y in (-.5, .5) for z in (-.5, .5)]
faces = [(1, 3, 4, 2), (5, 6, 8, 7), (1, 2, 6, 5), (3, 7, 8, 4), (1, 5, 7, 3),
         (2, 4, 8, 6)]
cube.write_text('o ReliefCube\n' +
                ''.join(f'v {x} {y} {z}\n' for x, y, z in corners) +
                ''.join(f'f {a} {b} {c}\nf {a} {c} {d}\n'
                        for a, b, c, d in faces))
u, v = np.meshgrid((np.arange(64) + .5) / 64, (np.arange(64) + .5) / 64)
r = np.hypot(u - .5, v - .5) * 2
rings = np.clip(1 - r, 0, 1) * (.5 + .5 * np.cos(r * 6 * math.pi))
height_path = root / 'rings16.png'
Image.fromarray(np.round(rings * 65535).astype(np.uint16)).save(height_path)

app = Formwright(root / 'agent')
app.launch(env={'LOCALAPPDATA': win(root / 'appdata')})


def state():
    return app.call('state', timeout=60)


def keys(*chords):
    app.call('keys', keys=list(chords))


def sculpt():
    return state()['sculpt']


def stroke(x0=.46, x1=.54, y=.5):
    w, h = state()['screen']
    app.call('stroke', protect=False, strokes=[
        {'points': [[w * x0, h * y, 1], [w * x1, h * y, 1]],
         'duration': .3}])
    app.call('wait', frames=3)


def wait_message(prefix, frames=600):
    for _ in range(frames):
        if any(m.startswith(prefix) for m in state()['messages'][-4:]):
            return
        app.call('wait', frames=3)
    raise AssertionError(f'no "{prefix}" message: {state()["messages"][-4:]}')


try:
    app.call('open', path=win(cube), force=True)
    app.call('set', values={'camera.target': [0, 0, 0], 'camera.yaw': 0,
                            'camera.pitch': 0, 'camera.distance': 2.2,
                            'camera.ortho': False, 'shading': 'material',
                            'panel.properties': False,
                            'panel.outliner': False,
                            'panel.world_editor': False})
    keys('y')
    assert state()['mode'] == 'sculpt_voxel', state()['mode']
    app.call('set', values={'sculpt.tool': 'paint', 'voxel_brush.radius': .2,
                            'voxel_brush.symmetry_x': False,
                            'voxel_brush.symmetry_y': False,
                            'voxel_brush.symmetry_z': False})
    # No material channel armed: a relief stroke must leave the paint be.
    for name in ('base_color', 'roughness', 'metallic', 'emissive',
                 'subsurface', 'emission_strength', 'subsurface_radius',
                 'subsurface_scale'):
        try:
            app.call('set', values={'paint.channel': name,
                                    'paint.armed': False})
        except RuntimeError:
            pass
    app.call('set', values={'paint.alpha_file': win(height_path),
                            'paint.image_channel': 'grayscale',
                            'paint.image_usage': 'height_profile',
                            'paint.profile_strength': 2.0,
                            'paint.profile_invert': False})
    empty = sculpt()
    assert empty['relief_cells'] == 0, empty
    stroke()
    raised = sculpt()
    assert raised['relief_cells'] > 0, raised
    assert raised['revision'] == empty['revision'], 'relief moved the shape'
    assert raised['paint_hash'] == empty['paint_hash'], 'relief painted'
    app.call('screenshot', path=win(root / 'relief-live.png'))
    keys('ctrl+z')
    assert sculpt()['relief_hash'] == empty['relief_hash'], 'undo differs'
    keys('ctrl+shift+z')
    assert sculpt()['relief_hash'] == raised['relief_hash'], 'redo differs'
    print('PASS relief stroke, shape and paint kept, undo/redo', flush=True)

    app.call('set', values={'paint.profile_invert': True})
    stroke(y=.4)
    carved = sculpt()
    assert carved['relief_hash'] != raised['relief_hash'], 'invert no-op'
    keys('ctrl+z')
    assert sculpt()['relief_hash'] == raised['relief_hash']
    app.call('set', values={'paint.profile_invert': False,
                            'voxel_paint.relief_erase': True})
    stroke()
    erased = sculpt()
    assert erased['relief_hash'] != raised['relief_hash'], 'erase no-op'
    keys('ctrl+z')
    assert sculpt()['relief_hash'] == raised['relief_hash']
    app.call('set', values={'voxel_paint.relief_erase': False})
    print('PASS inverted relief and erase, each undone exactly', flush=True)

    # Coverage: the image limits where an armed channel is painted.
    app.call('set', values={'paint.image_usage': 'coverage',
                            'paint.channel': 'base_color',
                            'paint.armed': True,
                            'paint.color': [.8, .05, .03]})
    stroke(y=.6)
    masked = sculpt()
    assert masked['paint_samples'] > 0, masked
    assert masked['relief_hash'] == raised['relief_hash'], 'coverage relief'
    keys('ctrl+z')
    app.call('set', values={'paint.image_enabled': False})
    stroke(y=.6)
    plain = sculpt()
    keys('ctrl+z')
    app.call('set', values={'paint.image_enabled': True})
    # The rings fill the round brush, so the same samples are reached; the
    # image changes how much paint each takes.
    assert masked['paint_samples'] <= plain['paint_samples'], (masked, plain)
    assert masked['paint_hash'] != plain['paint_hash'], 'image ignored'
    print('PASS image coverage', masked['paint_samples'], 'samples, image-'
          'modulated', flush=True)

    keys('tab')
    assert state()['mode'] == 'object', state()['mode']
    assert sculpt()['scene_reliefs'] == 1, sculpt()
    app.call('wait', frames=5)
    app.call('screenshot', path=win(root / 'relief-committed.png'))
    keys('ctrl+s')
    wait_message('Saved project')
    project = root / 'relief-cube.andcc'
    assert project.exists(), list(root.iterdir())
    app.call('open', path=win(project), force=True)
    assert sculpt()['scene_reliefs'] == 1, 'relief layer lost on reopen'
    app.call('wait', frames=5)
    app.call('screenshot', path=win(root / 'relief-reopened.png'))
    keys('y')
    assert state()['mode'] == 'sculpt_voxel'
    assert sculpt()['relief_hash'] == raised['relief_hash'], \
        'reopened relief differs'
    print('PASS commit, save, reopen and re-entry keep the relief', flush=True)
    (root / 'results.json').write_text(json.dumps(
        {'raised': raised, 'masked': masked, 'plain': plain}, indent=2))
finally:
    try:
        app.call('quit', force=True, timeout=30)
    except Exception as error:  # the session may already be gone
        print('quit:', error)
