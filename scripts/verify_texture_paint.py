#!/usr/bin/env python3
"""Compare paint/undo/redo exports in a PRIVATE hidden viewport agent session.

Opens the generated grid-1.obj, replaces fixture exports and quits the session.
Run for reference and fast child environments, then compare export SHA256 maps.
"""
import argparse
import sys, json, shutil, time, hashlib
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--fixtures', type=Path, required=True)
parser.add_argument('--application-fixture', required=True)
parser.add_argument('--agent', type=Path, required=True)
parser.add_argument('--variant', choices=['fast', 'reference'], required=True)
args = parser.parse_args()
root = args.fixtures
app = Formwright(args.agent)
variant = args.variant
out = root / f'verify-{variant}'
out.mkdir(exist_ok=True)

def keys(*x):
    app.call('keys', keys=list(x))

def export(name):
    for p in root.glob('grid-1_*.png'):
        p.unlink()
    keys('ctrl+shift+s')
    for _ in range(100):
        m = app.call('state')['messages'][-1]
        if m.startswith('Exported'):
            break
        assert not m.startswith('Export failed'), m
        app.call('wait', frames=2)
    else:
        raise RuntimeError('export did not complete')
    files = list(root.glob('grid-1_*.png'))
    assert files, m
    target = out / name
    target.mkdir(exist_ok=True)
    for p in files:
        shutil.copy2(p, target / p.name)
    return {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in files}

def setup(ortho, mirror):
    app.call('open', path=args.application_fixture, force=True)
    app.call('state')
    keys('r', 'y', '2', '5', 'enter', 's', 'x', '1', '.', '2', 'enter')
    app.call('set', values={'camera.target': [0, 0, 0], 'camera.yaw': 0.12, 'camera.pitch': 0.15, 'camera.distance': 3, 'camera.ortho': ortho, 'shading': 'material', 'panel.properties': False, 'panel.outliner': False, 'panel.tools': False, 'panel.world_editor': False})
    keys('p', 'ctrl+n')
    app.call('set', values={'paint.material': 'gold', 'paint.channel': 'base_color', 'paint.color': [0.8, 0.05, 0.02], 'paint.opacity': 0.8, 'paint.radius': 35})
    if mirror:
        keys('x')
    app.call('wait', frames=8)

def stroke():
    (w, h) = app.call('state')['screen']
    app.call('stroke', protect=False, speed=1000, strokes=[{'points': [[w * 0.46, h * 0.48, 1], [w * 0.54, h * 0.53, 1]], 'duration': 0.25}])
for ortho in [False, True]:
    for mirror in [False, True]:
        name = f'ortho-{ortho}-mirror-{mirror}'
        setup(ortho, mirror)
        stroke()
        keys('ctrl+z')
        blank = export(name + '-blank')
        stroke()
        s = app.call('state')
        timing = s['paint_timing']
        assert timing['landed'], s['messages']
        if variant == 'fast':
            assert timing['cpu_coverage'] > 0, timing
        else:
            assert timing['cpu_coverage'] == 0, timing
        painted = export(name + '-paint')
        assert painted != blank
        keys('ctrl+z')
        assert export(name + '-undo') == blank
        keys('ctrl+shift+z')
        assert export(name + '-redo') == painted
        (out / f'{name}.json').write_text(json.dumps({'timing': timing, 'maps': painted}))
        print(name, timing, painted, flush=True)
app.call('quit', force=True)
print('PASS paint/undo/redo exports', variant)
