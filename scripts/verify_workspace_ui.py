#!/usr/bin/env python3
"""Exercise visible workspace controls on an isolated running default scene.

Launch formwright_viewport --headless --agent DIR, then run this with --dir DIR.
This modifies that test scene and leaves it in Object mode.
"""
import argparse
import json
import math
from formwright_agent import Formwright


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--dir', required=True)
    args = parser.parse_args()
    app = Formwright(args.dir)

    def state():
        return app.call('state')

    def control(label, popup=None):
        items = state()['workspace']['controls']
        matches = [c for c in items if c['label'] == label and
                   (popup is None or c['popup'] == popup)]
        assert matches, f'No visible control: {label}'
        icons = [c for c in matches if c.get('icon_only')]
        return icons[-1] if icons else matches[-1]

    def click(label, popup=None, first=False):
        c = control(label, popup)
        if first:
            c = min((c for c in state()['workspace']['controls'] if c['label'] == label and c['popup'] == bool(popup)), key=lambda c:c['rect'][1])
        assert c['enabled'], f'Disabled: {label}'
        x, y, w, h = c['rect']
        scale = state()['ui_scale']
        app.call('mouse', actions=[{'click': [(x+w/2)*scale, (y+h/2)*scale], 'button': 'left'}])

    def choose_mode():
        c = next(c for c in state()['workspace']['controls'] if c['dropdown'])
        x, y, w, h = c['rect']
        s = state()['ui_scale']
        app.call('mouse', actions=[{'click': [(x+w/2)*s, (y+h/2)*s]}])

    def enter(label, value):
        click(label)
        assert state()['workspace']['typing']
        app.call('text', text=str(value))
        app.call('keys', keys=['enter'])

    app.call('wait', frames=10)  # the first frame lays the controls out
    # The Outliner's own icons are not Properties tabs.
    tabs = [c for c in state()['workspace']['controls']
            if c.get('icon_only') and c['label'] not in ('New Collection', 'Filter')]
    assert len(tabs) == 5
    assert len({c['rect'][0] for c in tabs}) == 1
    assert len({c['rect'][1] for c in tabs}) == 5
    assert {c['label'] for c in tabs} == {'Object','Tool','Material','World','Render'}
    assert all(c['hint'] for c in tabs)
    assert not state()['workspace']['tools'], 'Object mode should not show a tool shelf'
    assert not any(c['label'] == 'Move' and not c['popup'] for c in state()['workspace']['controls'])

    # The outliner and workspace use the same header and panel coordinates.
    click('File')
    assert state()['workspace']['menu'] == 0
    app.call('keys', keys=['esc'])
    click('Find...')
    app.call('text', text='Light')
    rows = state()['workspace']['outliner_rows']
    assert rows and all(r['name'] == 'Light' for r in rows)
    app.call('keys', keys=['esc'])
    row = next(r for r in state()['workspace']['outliner_rows'] if r['name'] == 'Light')
    x, y, w, h = row['rect']
    scale = state()['ui_scale']
    app.call('mouse', actions=[{'click': [(x+w/2)*scale, (y+h/2)*scale]}])
    assert any(o['name'] == 'Light' and o['selected'] for o in state()['objects'])
    row = next(r for r in state()['workspace']['outliner_rows'] if r['name'] == 'Cube')
    x, y, w, h = row['rect']
    app.call('mouse', actions=[{'click': [(x+w/2)*scale, (y+h/2)*scale], 'button': 'right'}])
    assert any(o['name'] == 'Cube' and o['selected'] for o in state()['objects'])
    assert state()['workspace']['menu'] == 9
    app.call('keys', keys=['esc'])

    choose_mode()
    click('Sculpt', True)
    assert state()['mode'] == 'sculpt_surface'
    # Sculpt's tools are in the Tool tab; the left shelf is UV Edit's.
    assert not state()['workspace']['tools']
    assert state()['workspace']['tab'] == 1
    click('Smooth', False)
    assert app.call('get', names=['surface_brush.mode'])['surface_brush.mode'] == 'smooth'
    enter('Strength', 0.42)
    assert math.isclose(app.call('get', names=['surface_brush.strength'])['surface_brush.strength'], 0.42, abs_tol=1e-5)
    assert not state()['unsaved'], 'Changing tool settings should not sculpt the mesh'
    click('Object', False, True)
    popup = [c for c in state()['workspace']['controls'] if c['popup']]
    assert any(not c['enabled'] for c in popup), 'Object actions should explain mode restrictions'
    app.call('keys', keys=['esc'])
    choose_mode()
    click('Object', True)
    assert state()['mode'] == 'object'
    assert not state()['workspace']['tools']
    click('Object')  # the Properties tab: leaving Sculpt stays on Tool
    enter('Location X', 0.25)
    assert math.isclose(control('Location X')['value'], 0.25, abs_tol=1e-6)
    app.call('command', name='edit.undo')
    assert math.isclose(control('Location X')['value'], 0, abs_tol=1e-6)
    app.call('command', name='edit.redo')
    assert math.isclose(control('Location X')['value'], 0.25, abs_tol=1e-6)
    enter('Scale X', 0)
    assert math.isclose(control('Scale X')['value'], 1, abs_tol=1e-6), 'Rejected scale must restore the model'
    click('World')
    click('Source: Auto')
    assert {'Auto','Sky and sun','HDRI','Scene colour','Off'} <= {c['label'] for c in state()['workspace']['controls'] if c['popup']}
    app.call('keys', keys=['esc'])
    click('Object')
    # A numeric drag is one edit, and panel clicks never become scene strokes.
    c = control('Location X')
    scale = state()['ui_scale']
    x, y, w, h = c['rect']
    point = [(x+w/2)*scale, (y+h/2)*scale]
    app.call('mouse', actions=[{'drag': [point, [point[0]+24*scale, point[1]]], 'steps': 6}])
    assert control('Location X')['value'] > 0.25
    app.call('command', name='edit.undo')
    assert math.isclose(control('Location X')['value'], 0.25, abs_tol=1e-6)
    point = [state()['screen'][0]*0.52, state()['screen'][1]*0.75]
    app.call('mouse', actions=[{'click': point, 'button': 'right'}])
    assert state()['workspace']['menu'] == 9
    app.call('keys', keys=['esc'])
    camera = state()['camera']
    app.call('mouse', actions=[{'drag': [point, [point[0]+48, point[1]]], 'button': 'right', 'steps': 6}])
    assert state()['workspace']['menu'] == -1
    assert state()['camera'] != camera, 'Right-drag must retain navigation'
    before = len(state()['objects'])
    click('Add', False, True)
    click('UV Sphere', True)
    assert len(state()['objects']) == before + 1
    assert state()['workspace']['menu'] == -1
    shot = app.call('screenshot')
    print(json.dumps({'ok': True, 'checks': ['global header','outliner Find','outliner click alignment','outliner context selection','mode dropdown','brush shelf','typed strength','no click-through sculpt','disabled actions','transform undo/redo','invalid transform rollback','world choices','one-click primitive','one undo per numeric drag','right-click menu','right-drag navigation'], 'screenshot': shot}, indent=2))


if __name__ == '__main__':
    main()
