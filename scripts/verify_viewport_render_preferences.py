#!/usr/bin/env python3
"""Check viewport defaults and per-project persistence on isolated fixtures.

Usage: verify_viewport_render_preferences.py AGENT_DIR [restart]
Expects /tmp/formwright-viewport-prefs-{a,b}.gltf. Edits their render sidecars;
never use user data.
Run again with 'restart' after relaunching the app on fixture A.
"""
import json
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
names = ["render.viewport_resolution", "render.viewport_denoise",
         "render.viewport_samples", "render.tone_map", "render.exposure",
         "render.denoise_strength", "render.gpu"]
expected_path = Path('/tmp/formwright-viewport-prefs-expected.json')


def settings():
    return app.call("get", names=names)


def wait_for(expected):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        actual = settings()
        if actual == expected:
            return
        time.sleep(.1)
    raise AssertionError((actual, expected))


if len(sys.argv) > 2 and sys.argv[2] == 'restart':
    wait_for(json.loads(expected_path.read_text()))
    print('PASS: viewport settings survive a fresh application session', flush=True)
    app.call('quit', force=True)
    sys.exit(0)

app.call('set', values={'shading': 'solid', 'panel.world_editor': False})
defaults = settings()
assert defaults['render.viewport_resolution'] == '1080p', defaults
assert defaults['render.viewport_denoise'].lower() == 'off', defaults
app.call('set', values={'render.viewport_resolution': '1/3',
                        'render.viewport_denoise': 'edge-aware',
                        'render.viewport_samples': 64,
                        'render.tone_map': 'filmic',
                        'render.exposure': 1.5,
                        'render.denoise_strength': .75,
                        'render.gpu': False})
expected = settings()
assert expected != defaults
expected_path.write_text(json.dumps(expected))
project_a = r'\\wsl.localhost\Ubuntu\tmp\formwright-viewport-prefs-a.gltf'
app.call('open', path=r'\\wsl.localhost\Ubuntu\tmp\formwright-viewport-prefs-b.gltf', force=True)
wait_for(defaults)
app.call('set', values={'render.viewport_resolution': '1/2',
                        'render.viewport_denoise': 'off'})
app.call('open', path=project_a, force=True)
wait_for(expected)
print('PASS: 1080p/off defaults, independent project settings and sidecar reload', flush=True)
app.call('quit', force=True)
