#!/usr/bin/env python3
"""Install a prepared sky beside a project, backing up its world graph.

The .andcc project and source Blender file are never written.
"""
import argparse
from datetime import datetime
import json
from pathlib import Path
import shutil


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--project', type=Path, required=True)
    parser.add_argument('--assets', type=Path, required=True)
    args = parser.parse_args()
    world = args.project.with_suffix('.world.json')
    current = json.loads(world.read_text())
    original = json.loads((args.assets / 'original.world.json').read_text())
    if current != original:
        raise SystemExit('World graph changed since the preview; regenerate the proposal before installing.')
    replacement = json.loads((args.assets / 'preview.world.json').read_text())
    folder = world.parent / 'sky-reuse-20261027'
    folder.mkdir(exist_ok=True)
    for name in ('sculpture-night.hdr', 'manifest.json', 'preview.png'):
        shutil.copy2(args.assets / name, folder / name)
    replacement['nodes']['Night Sky']['path'] = folder.name + '/sculpture-night.hdr'
    backup = world.with_name(world.stem + '.before-reuse-' + datetime.now().strftime('%Y%m%d-%H%M%S') + '.json')
    shutil.copy2(world, backup)
    temporary = world.with_suffix('.json.tmp')
    temporary.write_text(json.dumps(replacement, indent=2) + '\n')
    temporary.replace(world)
    print(json.dumps({'world': str(world), 'backup': str(backup), 'assets': str(folder)}, indent=2))


if __name__ == '__main__':
    main()
