"""Full refresh, original indexer, fault recovery, and optional real Creator oracle."""
import argparse
import hashlib
import json
import os
import plistlib
from pathlib import Path
import shutil
import subprocess
import uuid

from PIL import Image
from gui_atlas_tools import junction, deny_replace
from cocos_meta_parity import PROJECT, CLIENT, create_project, run_creator

ROOT = Path(__file__).resolve().parents[1]
DRIVER = ROOT / 'gui_imgui/build/atlas_refresh_driver.exe'
API = PROJECT / 'packages/creator-luacpp-support/API.js'
REAL_INDEX = PROJECT / 'Tools/SpriteNameToFile/SpriteNameToFile.exe'


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(value if isinstance(value, str) else json.dumps(value, ensure_ascii=False, indent=2), encoding='utf-8')


def invoke(out, project, **options):
    request = out / ('request-' + uuid.uuid4().hex[:8] + '.json')
    write(request, {'project': str(project), **options})
    env = os.environ.copy()
    env.pop('PREFAB_PREVIEW_ATLAS_TOOLS', None)
    result = subprocess.run([str(DRIVER), str(request.relative_to(ROOT))], cwd=ROOT, env=env,
                            capture_output=True, timeout=60)
    assert result.returncode == 0, result.stderr.decode('utf-8', errors='replace')
    data = json.loads(result.stdout)
    write(request.with_suffix('.result.json'), data)
    return data


def fixture(out, name, samples=('RevivePanel',)):
    game = out / name / 'game'
    project = game / 'tools/CocosCreator/project'
    mui = game / 'client/mui'
    for root in ('UIAtlas', 'UIAtlas2', 'Resource', 'Lua/Tab'):
        (mui / root).mkdir(parents=True, exist_ok=True)
    (project / 'assets').mkdir(parents=True, exist_ok=True)
    for root in ('UIAtlas', 'UIAtlas2'):
        junction(project / 'assets' / root, mui / root)
    tool = project / 'Tools/SpriteNameToFile'
    tool.mkdir(parents=True)
    shutil.copyfile(REAL_INDEX, tool / REAL_INDEX.name)
    write(tool / 'SpriteNameToFile.ini', '../../../../../client/mui/Lua/Tab\n'
          '../../../../../client/mui/UIAtlas\n../../../../../client/mui/UIAtlas2\n../../../../../client/mui/Resource\n')
    for name in samples:
        for suffix in ('.png', '.plist', '.ktx', '.json', '.png.meta', '.plist.meta', '.json.meta', '.ktx.meta'):
            source = CLIENT / 'UIAtlas2' / (name + suffix)
            target = mui / 'UIAtlas2' / (name + suffix)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
    return project, mui, tool, mui / 'Lua/Tab/UISpriteNameToFileTab.lua'


def hashes(paths):
    return {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in paths}


def assets(project):
    return {p.relative_to(project / 'assets').as_posix(): p.read_bytes()
            for p in (project / 'assets').rglob('*') if p.is_file() and (p.name.endswith('.meta') or p.suffix == '.json')}


def basics(out):
    project, mui, tool, index = fixture(out, '基本')
    images = [p for p in mui.rglob('*') if p.suffix in ('.png', '.plist', '.ktx')]
    before = hashes(images)
    result = invoke(out, project)['result']
    assert result['ok'] and result['completed'] == 1 and result['index_status'] == 'succeeded', result
    first, mapping = assets(project), index.read_bytes()
    result = invoke(out, project)['result']
    assert result['ok'] and assets(project) == first and index.read_bytes() == mapping, result
    assert hashes(images) == before

    plist = mui / 'UIAtlas2/RevivePanel.plist'
    plist_meta = plist.with_suffix('.plist.meta')
    original_plist = plist.read_bytes()
    original_meta = json.loads(plist_meta.read_bytes())
    packed = plistlib.loads(original_plist)
    removed = next(iter(packed['frames']))
    del packed['frames'][removed]
    plist.write_bytes(plistlib.dumps(packed))
    result = invoke(out, project)['result']
    assert result['ok'] and removed not in json.loads(plist_meta.read_bytes())['subMetas'], result
    plist.write_bytes(original_plist)
    result = invoke(out, project)['result']
    assert result['ok'], result
    restored = json.loads(plist_meta.read_bytes())['subMetas']
    assert restored[removed]['uuid'] != original_meta['subMetas'][removed]['uuid']
    for name in restored:
        if name != removed: assert restored[name]['uuid'] == original_meta['subMetas'][name]['uuid']
    assert hashes(images) == before

    # Reuse the actual indexer to verify duplicate names and Resource entries.
    shutil.copyfile(mui / 'UIAtlas2/RevivePanel.json', mui / 'Resource/duplicate.json')
    result = invoke(out, project)['result']
    assert result['ok'], result
    expected = index.read_bytes()
    subprocess.run([str(tool / REAL_INDEX.name)], cwd=tool, check=True, capture_output=True)
    assert index.read_bytes() == expected

    # Legacy META-only atlas, integer-like key order, decimals and slash escaping.
    png = mui / 'UIAtlas/中文图集.png'
    Image.new('RGBA', (8, 8)).save(png)
    frame = {'trimX': 0.0, 'trimY': -0.0, 'width': 8, 'height': 8, 'rawWidth': 8, 'rawHeight': 8,
             'offsetX': 1e-7, 'offsetY': 1e-6, 'rotated': True, 'borderLeft': 0.5,
             'borderRight': 0, 'borderTop': 0, 'borderBottom': 0, 'texture_path': 'UIAtlas\\中文图集.png'}
    write(png.with_suffix('.plist.meta'), {'uuid': str(uuid.uuid4()), 'subMetas':
          {'中文\\帧.png': frame, '10': frame, '2': frame, 'missing': {}}})
    result = invoke(out, project)['result']
    assert result['ok'], result
    exported = json.loads(png.with_suffix('.json').read_bytes())
    assert [f['name'] for f in exported] == ['2', '10', '中文/帧.png', 'missing']
    assert exported[-1]['centerRect'] == {'w': None, 'h': None}
    assert '1e-7' in png.with_suffix('.json').read_text('utf-8')

    # One atlas fails but its valid old JSON remains available to the indexer.
    broken = mui / 'UIAtlas/broken.png'
    Image.new('RGBA', (2, 2)).save(broken)
    write(broken.with_suffix('.json'), [{'name': 'old-frame'}])
    old = broken.with_suffix('.json').read_bytes()
    result = invoke(out, project)['result']
    assert not result['ok'] and result['failed'] == 1 and result['index_status'] == 'succeeded', result
    assert broken.with_suffix('.json').read_bytes() == old and 'old-frame' in index.read_text('utf-8')

    directory_meta = project / 'assets/UIAtlas2.meta'
    directory_document = json.loads(directory_meta.read_bytes())
    directory_document['ver'] = 'old'; write(directory_meta, directory_document)
    result = invoke(out, project, lock_stage='扫描 Atlas', lock_file=str(directory_meta))['result']
    assert not result['ok'] and result['failed'] == 2 and result['index_status'] == 'succeeded', result

    # JSON/META pair is rolled back if the second publication is locked.
    target = mui / 'UIAtlas2/RevivePanel.json'
    meta = target.with_suffix('.json.meta')
    write(target, [{'name': 'retained'}])
    document = json.loads(meta.read_bytes()); document['ver'] = 'old'; write(meta, document)
    pair = [target.read_bytes(), meta.read_bytes()]
    result = invoke(out, project, lock_stage='导出 JSON：', lock_file=str(meta))['result']
    assert not result['ok'] and [target.read_bytes(), meta.read_bytes()] == pair, result
    assert result['index_status'] == 'succeeded', result

    # Existing index lock / OS sharing violation must fail before any asset writes.
    before = assets(project)
    with deny_replace(index):
        result = invoke(out, project)['result']
    assert not result['ok'] and result['completed'] == 0 and assets(project) == before, result
    lock_request = out / 'lock.json'
    write(lock_request, {'op': 'lock', 'index': str(index), 'delay_ms': 2500})
    holding = subprocess.Popen([str(DRIVER), str(lock_request.relative_to(ROOT))], cwd=ROOT, stdout=subprocess.PIPE)
    try:
        assert holding.stdout.readline().strip() == b'READY'
        result = invoke(out, project)['result']
        assert not result['ok'] and result['completed'] == 0 and assets(project) == before, result
    finally:
        holding.wait(timeout=10)

    executable = tool / REAL_INDEX.name
    executable.rename(tool / 'saved.exe')
    result = invoke(out, project)['result']
    assert not result['ok'] and assets(project) == before and result['index_status'] == 'skipped', result
    shutil.copyfile(DRIVER, executable)
    for options in ({}, {'timeout_ms': 150}, {'cancel_stage': '生成游戏映射表', 'cancel_after_ms': 250}):
        write(tool / 'index-test.json', {'output': str(index), 'delay_ms': 10000 if options else 0})
        original = index.read_bytes()
        result = invoke(out, project, **options)['result']
        assert not result['ok'] and result['index_status'] == 'failed' and index.read_bytes() == original, result
        if 'cancel_stage' in options: assert result['cancelled']
    result = invoke(out, project, cancel_stage='扫描 Atlas')['result']
    assert result['cancelled'] and result['completed'] == 0 and result['index_status'] == 'skipped', result
    index.unlink()
    write(tool / 'index-test.json', {'output': str(index), 'delay_ms': 0})
    result = invoke(out, project)['result']
    assert result['index_status'] == 'failed' and not index.exists(), result
    empty, _, _, _ = fixture(out, '空工程', samples=())
    result = invoke(out, empty)['result']
    assert result['ok'] and result['completed'] == 0 and result['index_status'] == 'succeeded', result
    print('PASS refresh, metadata, index, duplicates, partial failure, rollback, cancellation, timeout and locks', flush=True)


def install_oracle(project, index, mode='refresh', cases=()):
    create_project(project)
    shutil.copyfile(ROOT / 'tests/cocos_atlas_refresh_oracle.js', project / 'packages/meta-parity/main.js')
    shutil.copyfile(API, project / 'oracle-api.js')
    write(project / 'refresh-oracle.json', {'mode': mode, 'index': str(index), 'export_cases': list(map(str, cases))})


def compare_meta(expected, actual, initial):
    assert expected.keys() == actual.keys(), (expected.keys() - actual.keys(), actual.keys() - expected.keys())
    ids = {}
    def identities(a, b):
        if isinstance(a, dict):
            assert isinstance(b, dict) and a.keys() == b.keys(), (a, b)
            for key, value in a.items():
                if key == 'uuid':
                    assert uuid.UUID(b[key]).version == 4
                    ids[value] = b[key]
                else: identities(value, b[key])
        elif isinstance(a, list):
            assert len(a) == len(b)
            for x, y in zip(a, b): identities(x, y)
    for name in expected:
        if name.endswith('.meta'): identities(json.loads(expected[name]), json.loads(actual[name]))
    def preserved(old, new):
        if isinstance(old, dict):
            for key, value in old.items():
                if key == 'uuid' and value: assert new.get(key) == value, (old, new)
                elif key in new: preserved(value, new[key])
        elif isinstance(old, list) and isinstance(new, list):
            for a, b in zip(old, new): preserved(a, b)
    for name, data in initial.items():
        if name.endswith('.meta'):
            preserved(json.loads(data), json.loads(actual[name]))
    for name, data in expected.items():
        text = data.decode('utf-8')
        if name.endswith('.meta'):
            for old, new in ids.items(): text = text.replace(old, new)
        assert text.encode('utf-8') == actual[name], name


def creator(out):
    for mode in ('existing', 'missing'):
        oracle, omui, _, oi = fixture(out, 'oracle-' + mode, samples=('RevivePanel', 'Achievement/Achievement'))
        independent, tmui, _, ti = fixture(out, 'independent-' + mode, samples=('RevivePanel', 'Achievement/Achievement'))
        # Both branches begin with identical inputs. Cover new JSON identity as
        # well as an entirely cold import without any asset identities.
        for mui in (omui, tmui):
            missing = list(mui.rglob('*.meta')) if mode == 'missing' else [mui / 'UIAtlas2/RevivePanel.json.meta']
            if mode == 'missing': missing += list(mui.rglob('*.json'))
            for file in missing: file.unlink()
        initial = assets(independent)
        install_oracle(oracle, oi)
        baseline = run_creator(oracle, 'full-refresh-' + mode)
        result = invoke(out, independent)['result']
        assert result['ok'] and result['completed'] == 2, result
        expected = {k: v.encode('utf-8') for k, v in baseline['snapshots']['final'].items()
                    if k.startswith(('UIAtlas/', 'UIAtlas2/')) or k in ('UIAtlas.meta', 'UIAtlas2.meta')}
        actual = assets(independent)
        compare_meta(expected, actual, initial)
        assert oi.read_bytes() == ti.read_bytes(), 'Lua bytes differ'
        install_oracle(independent, ti, mode='import')
        roundtrip = run_creator(independent, 'tool-roundtrip-' + mode)
        after = {k: v.encode('utf-8') for k, v in roundtrip['snapshots']['final'].items()
                 if k.startswith(('UIAtlas/', 'UIAtlas2/')) or k in ('UIAtlas.meta', 'UIAtlas2.meta')}
        assert actual == after, [k for k in actual if actual[k] != after.get(k)]

    # Compare export bytes against unmodified API.RefreshAtlasAsset, including
    # fields that an ordinary Creator import would remove or fill with defaults.
    legacy = out / 'legacy-oracle'; legacy.mkdir()
    png = legacy / '中文.png'
    frame = {'trimX': 0.0, 'trimY': -0.0, 'width': 1e20, 'height': 1e21, 'rawWidth': 8, 'rawHeight': 8,
             'offsetX': 1e-7, 'offsetY': 1e-6, 'rotated': True, 'borderLeft': 0.5,
             'borderRight': 0, 'borderTop': 0, 'borderBottom': 0, 'texture_path': 'UIAtlas\\中文图集.png'}
    document = {'subMetas': {'中文\\帧.png': frame, '10': frame, '2': frame, 'missing': {},
                            'null': {**frame, 'texture_path': None}, 'no-center': {**frame, 'borderLeft': 0, 'borderRgith': 0}}}
    write(png.with_suffix('.plist.meta'), document)
    install_oracle(oracle, oi, mode='import', cases=(png,))
    run_creator(oracle, 'legacy-export')
    actual_json = legacy / 'independent.json'
    invoke(out, independent, op='export', meta=str(png.with_suffix('.plist.meta')), output=str(actual_json))
    assert png.with_suffix('.json').read_bytes() == actual_json.read_bytes(), 'Original JS serialization differs'
    write(out / 'creator-comparison.json', {'json': 'byte-identical', 'index': 'byte-identical',
          'meta': 'byte-identical after new UUID substitution', 'roundtrip': 'byte-identical', 'legacy_json': 'byte-identical'})
    print('PASS real Creator JSON/META/index parity, original JS serialization, and byte-stable reimport', flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--creator', action='store_true')
    args = parser.parse_args()
    out = ROOT / 'tests/out/atlas_refresh_parity' / uuid.uuid4().hex[:8]
    out.mkdir(parents=True)
    sources = [API, REAL_INDEX]
    for sample in ('RevivePanel', 'Achievement/Achievement'):
        sources += list((CLIENT / 'UIAtlas2' / sample).parent.glob(Path(sample).name + '.*'))
    original = hashes(p for p in sources if p.is_file())
    print('OUTPUT', out, flush=True)
    try:
        basics(out)
        if args.creator: creator(out)
    finally:
        assert hashes(map(Path, original)) == original, 'Production inputs changed'
    print('PASS source files unchanged', flush=True)


if __name__ == '__main__':
    main()
