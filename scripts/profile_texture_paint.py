#!/usr/bin/env python3
"""Profile normal P strokes in a PRIVATE agent session; opens files and quits it.

Launch a fresh hidden Windows viewport with --agent DIR and generated grid-1.obj.
Run once normally and once with FORMWRIGHT_PAINT_GPU_COVERAGE=1 in the child env.
Use --generate to create fixtures before launching. Application paths may be UNC.
Trial zero warms the stroke path. Timings measure CPU work, not GPU completion.
"""
import argparse
import sys, json, time
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--fixtures', type=Path, required=True)
parser.add_argument('--application-fixtures', help='Fixture directory as seen by the application')
parser.add_argument('--agent', type=Path)
parser.add_argument('--variant', default='normal')
parser.add_argument('--output', type=Path)
parser.add_argument('--generate', action='store_true')
args = parser.parse_args()
root = args.fixtures
if args.generate:
    root.mkdir(parents=True, exist_ok=True)
    for n in (1, 512):
        with (root / f'grid-{n}.obj').open('w') as f:
            f.write('o PaintGrid\n')
            for y in range(n + 1):
                for x in range(n + 1):
                    f.write(f'v {x / n - 0.5} {y / n - 0.5} 0\nvt {x / n} {y / n}\n')
            for y in range(n):
                for x in range(n):
                    a = y * (n + 1) + x + 1
                    b = a + 1
                    c = a + n + 1
                    d = c + 1
                    f.write(f'f {a}/{a} {b}/{b} {d}/{d}\nf {a}/{a} {d}/{d} {c}/{c}\n')
    sys.exit(0)
if not args.agent or not args.application_fixtures or (not args.output):
    parser.error('profiling requires --agent, --application-fixtures and --output')
app = Formwright(args.agent)
variant = args.variant
out = args.output
if out.exists():
    parser.error('output already exists; choose a new file')
for grid in [1, 512]:
    for resolution in [2048, 4096]:
        for layers in [1, 4]:
            path = args.application_fixtures.rstrip('/\\') + '/grid-' + str(grid) + '.obj'
            app.call('open', path=path, force=True)
            s = app.call('state')
            assert s['mode'] == 'object', s['mode']
            app.call('set', values={'camera.target': [0, 0, 0], 'camera.yaw': 0, 'camera.pitch': 0, 'camera.distance': 3, 'camera.ortho': False, 'shading': 'material', 'panel.properties': False, 'panel.outliner': False, 'panel.tools': False, 'panel.world_editor': False, 'paint.radius': 48, 'paint.opacity': 0.6, 'paint.spacing': 0.25, 'paint.color': [0.9, 0.1, 0.05]})
            if resolution == 4096:
                app.call('keys', keys=['ctrl+r'])
            app.call('keys', keys=['p'])
            for _ in range(layers - 1):
                app.call('keys', keys=['ctrl+n'])
            s = app.call('state')
            assert s['mode'] == 'paint', s['messages'][-5:]
            assert not s['paint_timing']['synchronized']
            assert s['paint_timing']['resolution'] == resolution, s['paint_timing']
            assert len(s['layers']) == layers, len(s['layers'])
            (w, h) = s['screen']
            for trial in range(4):
                start = time.perf_counter()
                app.call('stroke', protect=False, speed=1, strokes=[{'points': [[w * 0.46, h * 0.5, 1], [w * 0.54, h * 0.5, 1]], 'duration': 0.25}])
                wall = (time.perf_counter() - start) * 1000
                timing = app.call('state')['paint_timing']
                assert timing['landed'], timing
                row = {'variant': variant, 'grid': grid, 'triangles': 2 * grid * grid, 'resolution': resolution, 'layers': layers, 'trial': trial, 'wall_ms': wall, **timing}
                with out.open('a') as f:
                    f.write(json.dumps(row) + '\n')
                print(json.dumps(row), flush=True)
                app.call('keys', keys=['ctrl+z'])
app.call('quit', force=True)
