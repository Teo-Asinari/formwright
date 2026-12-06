#!/usr/bin/env python3
"""Check a recovered project in an isolated Windows agent session.

Usage: verify_project_compaction.py AGENT_DIR ORIGINAL_STATE_JSON
Saves/reopens this isolated file; never use the user's live session.
"""
import json
import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
original = json.loads(Path(sys.argv[2]).read_text())['result']
state = app.call('state', timeout=180)
assert len(state['objects']) == len(original['objects'])
checks = ['name', 'parent', 'collection', 'hide_viewport', 'hide_render',
          'exclude', 'hide_select', 'holdout', 'indirect_only',
          'shadow_catcher', 'flat_shading', 'color_tag', 'deleted', 'draws',
          'location', 'rotation', 'scale', 'world_center', 'world_axes']
for old, new in zip(original['objects'], state['objects']):
    for key in checks:
        a, b = old[key], new[key]
        if isinstance(a, list):
            assert len(a) == len(b)
            assert all(math.isclose(x, y, abs_tol=2e-5, rel_tol=2e-5)
                       for x, y in zip(a, b)), (old['name'], key, a, b)
        else:
            assert a == b, (old['name'], key, a, b)
print('PASS: all recovered object identities, hierarchy, transforms, visibility and face counts match live session', flush=True)
project = state['project']
app.call('keys', keys=['escape', 'ctrl+s'], timeout=180)
after = app.call('state', timeout=30)
assert not after['unsaved']
assert any('Saved project' in line for line in after['messages']), after['messages'][-5:]
assert not any('Save failed' in line for line in after['messages'])
app.call('open', path=project, force=True)
app.call('wait', frames=5, timeout=180)
reopened = app.call('state', timeout=180)
assert [o['name'] for o in reopened['objects']] == [o['name'] for o in state['objects']]
assert any(o['name'] == 'RearMonster_Outer_limbs_left.001.003' for o in reopened['objects'])
assert reopened['uv']['scene_seams'] == original['uv']['scene_seams']
print('PASS: recovered split saves/reopens in Windows with all objects and seams', flush=True)
