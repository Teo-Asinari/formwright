#!/usr/bin/env python3
"""Check exact paint preservation on a disposable painted voxel sculpt.

Usage: verify_voxel_paint_reentry.py AGENT_DIR
Start in voxel Sculpt with paint on a rotated/scaled mesh. Exits and re-enters
Sculpt twice, saves the disposable project, and reopens it. Never run against
a user's working session.
"""
import math
import sys

from formwright_agent import Formwright

app = Formwright(sys.argv[1])
initial = app.call('state')
assert initial['mode'] == 'sculpt_voxel', initial['mode']
expected = initial['sculpt']
assert expected['paint_samples'] > 0, expected
selected = [o['name'] for o in initial['objects'] if o['selected']]
assert len(selected) == 1, selected


def check():
    current = app.call('state')
    assert current['mode'] == 'sculpt_voxel', current['mode']
    actual = current['sculpt']
    for field in ('paint_hash', 'paint_samples'):
        assert actual[field] == expected[field], (field, expected, actual)
    assert math.isclose(actual['active_voxel_size'],
                        expected['active_voxel_size'], rel_tol=1e-6), actual
    assert any('as you left it' in message
               for message in current['messages'][-2:]), current['messages']


for _ in range(2):
    app.call('keys', keys=['y', 'y'])
    check()

app.call('keys', keys=['y', 'ctrl+s'])
project = app.call('state')['project']
assert project.endswith('.andcc'), project
app.call('open', path=project, force=True)
app.call('select', objects=selected)
app.call('keys', keys=['y'])
check()
print('PASS: voxel size and exact paint survive repeated sculpt re-entry '
      'and project reopen')
