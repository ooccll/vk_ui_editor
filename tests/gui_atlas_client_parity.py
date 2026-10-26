"""Repack versioned production slices in isolation; compare client and shell output."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import uuid

import gui_atlas_tools as atlas
from gui_atlas_pack_meta import preserve_atlas_registration
from atlas_registry import select_fixture
from cocos_meta_parity import SAMPLES, PROJECT, CLIENT, hashes, verify_sources, write


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, default=atlas.ROOT / 'gui_imgui/build/vk_ui_editor_debug.exe')
    args = parser.parse_args()
    source_paths, provenance, before = verify_sources()
    atlas.OUT = atlas.ROOT / 'tests/out/gui_atlas_client_parity' / uuid.uuid4().hex[:8]
    atlas.GAME = atlas.OUT / 'game'
    atlas.TOOLS = atlas.GAME / 'tools/CocosCreator/project/Tools'
    atlas.PROJECT = atlas.TOOLS.parent
    atlas.MUI = atlas.GAME / 'client/mui'
    atlas.SOURCE = atlas.OUT / 'input'
    atlas.PREFABS = atlas.PROJECT / 'assets/Prefab'
    atlas.fixture()
    right_tools = atlas.PROJECT / 'RightClickTools'
    (right_tools / 'TexUnpacker').mkdir(parents=True)
    shutil.copyfile(atlas.REAL_TOOLS / 'TexUnpacker/AtlasPacker.exe', right_tools / 'TexUnpacker/AtlasPacker.exe')
    for name in ('TexturePacker', 'Astcenc'):
        atlas.junction(right_tools / name, atlas.REAL_TOOLS / name)
    shutil.copytree(atlas.TOOLS / 'SpriteNameToFile', right_tools / 'SpriteNameToFile')
    select_fixture(right_tools)
    (atlas.OUT / 'svn-provenance.xml').write_text(provenance, encoding='utf-8')
    results = []
    try:
        for name in SAMPLES:
            source, target = PROJECT / 'UIAtlas2' / name, atlas.PROJECT / 'UIAtlas2' / name
            target.mkdir(parents=True)
            for image in sorted(source.glob('*.png')):
                shutil.copyfile(image, target / image.name)
            for src, dst in ((source, target), (source.parent, target.parent)):
                if (src / 'PackerParams.txt').exists():
                    shutil.copyfile(src / 'PackerParams.txt', dst / 'PackerParams.txt')
            old_base, new_base = CLIENT / 'UIAtlas2' / name, atlas.MUI / 'UIAtlas2' / name
            new_base.parent.mkdir(parents=True, exist_ok=True)
            extensions = ('.png', '.plist', '.ktx', '.json', '.png.meta', '.plist.meta', '.ktx.meta', '.json.meta')
            for ext in extensions:
                file = Path(str(old_base) + ext)
                if file.exists():
                    shutil.copyfile(file, Path(str(new_base) + ext))
            report = atlas.run(args.exe.resolve(), name.replace('/', '_'), [
                {'frame': 2, 'op': 'atlas-editor-open', 'directory': str(target)},
                {'frame': 4, 'op': 'atlas-browser-wait'},
                {'frame': 10, 'op': 'atlas-start', 'overwrite': True},
                {'frame': 16, 'op': 'atlas-wait'},
            ], frames=22, env={'PREFAB_PREVIEW_ATLAS_TOOLS': str(right_tools)})['atlas']
            assert report['result']['ok'], report
            entry = {'sample': name, 'client': {}, 'rightclick': {}, 'meta': {}}
            saved = atlas.OUT / 'tool-output' / name
            saved.parent.mkdir(parents=True, exist_ok=True)
            for ext in extensions:
                new = Path(str(new_base) + ext)
                shutil.copyfile(new, Path(str(saved) + ext))
                old = Path(str(old_base) + ext)
                entry['client'][ext] = old.exists() and old.read_bytes() == new.read_bytes()
                if ext.endswith('.meta') and old.exists():
                    a, b = json.loads(old.read_text(encoding='utf-8')), json.loads(new.read_text(encoding='utf-8'))
                    entry['meta'][ext] = a == b
                    assert a == b, (name, ext, a, b)
                    assert entry['client'][ext], (name, ext, 'META text differs from Creator/client')
            env = {**os.environ, 'PREFAB_RIGHTCLICK_TEST_EXE': str(right_tools / 'TexUnpacker/AtlasPacker.exe'),
                   'PREFAB_RIGHTCLICK_TEST_INPUT': str(target)}
            subprocess.run([str(atlas.ROOT / 'gui_imgui/build/atlas_tool_install_test.exe'), '--convert'],
                           env=env, check=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
            for ext in ('.png', '.plist', '.ktx'):
                entry['rightclick'][ext] = Path(str(saved) + ext).read_bytes() == Path(str(new_base) + ext).read_bytes()
                assert entry['rightclick'][ext], (name, ext, 'tool differs from actual shell packer')
            results.append(entry)
            write(atlas.OUT / 'comparison.json', results)
            print('CLIENT COMPARISON', entry, flush=True)
    finally:
        assert hashes(source_paths) == before, 'Production source or client file changed'
    print('PASS production slices, UUID/borders, shell parity; source/client unchanged', atlas.OUT, flush=True)


if __name__ == '__main__':
    with preserve_atlas_registration():
        main()
