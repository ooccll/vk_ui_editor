"""Real Creator 2.4.9 import oracle; production assets are copied and hash-checked."""
import argparse
import copy
import hashlib
import json
import os
import plistlib
from pathlib import Path
import re
import shutil
import subprocess
import time
import uuid

ROOT = Path(__file__).resolve().parents[1]
CREATOR = Path('C:/ProgramData/cocos/editors/Creator/2.4.9/CocosCreator.exe')
GAME = Path('G:/HD/sword3-products')
PROJECT = GAME / 'tools/CocosCreator/project'
CLIENT = GAME / 'client/mui'
SAMPLES = ('RevivePanel', 'Achievement/Achievement')
UUID = re.compile(r'^[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}$')


def read(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding='utf-8')


def hashes(paths):
    return {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in paths}


def verify_sources():
    paths = []
    for name in SAMPLES:
        source = PROJECT / 'UIAtlas2' / name
        paths += sorted(source.glob('*.png'))
        for directory in (source, source.parent):
            config = directory / 'PackerParams.txt'
            if config.exists() and config not in paths:
                paths.append(config)
        base = CLIENT / 'UIAtlas2' / name
        paths += [Path(str(base) + ext) for ext in
                  ('.png', '.plist', '.ktx', '.json', '.png.meta', '.plist.meta', '.ktx.meta', '.json.meta')
                  if Path(str(base) + ext).exists()]
    texture = CLIENT / 'Texture/18Congratulation/Img18Congratulation'
    paths += [Path(str(texture) + ext) for ext in ('.png', '.png.meta', '.ktx', '.ktx.meta')]
    # Every baseline must be versioned and unchanged; experimental 1/2 is never sampled.
    info = subprocess.run(['svn', 'info', '--xml', *map(str, paths)], check=True, capture_output=True)
    status = subprocess.run(['svn', 'status', '--xml', *map(str, paths)], check=True, capture_output=True)
    import xml.etree.ElementTree as ET
    entries = ET.fromstring(status.stdout).findall('.//entry')
    assert not entries, status.stdout.decode('utf-8', errors='replace')
    return paths, info.stdout.decode('utf-8'), hashes(paths)


def create_project(project):
    write(project / 'project.json', {'engine': 'cocos-creator-js', 'packages': 'packages',
          'name': 'MetaParity', 'id': str(uuid.uuid4()), 'version': '2.4.9', 'isNew': False})
    template = CREATOR.parent / 'resources/templates/hello-world'
    scene = read(template / 'assets/Scene/helloworld.fire')[:2]
    scene[1]['_children'] = []
    write(project / 'assets/Main.fire', scene)
    write(project / 'assets/Main.fire.meta', read(template / 'assets/Scene/helloworld.fire.meta'))
    write(project / 'settings/builder.json', read(template / 'settings/builder.json'))
    package = project / 'packages/meta-parity'
    write(package / 'package.json', {'name': 'meta-parity', 'version': '1.0.0', 'main': 'main.js'})
    shutil.copyfile(ROOT / 'tests/cocos_meta_oracle.js', package / 'main.js')


def run_creator(project, label, expected_exception=None):
    report = project / 'oracle-report.json'
    if report.exists():
        report.unlink()
    env = os.environ.copy()
    env.pop('ELECTRON_RUN_AS_NODE', None)
    log_path = project.parent / (label + '.log')
    with log_path.open('wb') as log:
        process = subprocess.Popen([str(CREATOR), '--path', str(project), '--build',
                                    'platform=web-mobile;debug=true', '--force'],
                                   env=env, stdout=log, stderr=subprocess.STDOUT,
                                   creationflags=subprocess.CREATE_NO_WINDOW)
        started = time.monotonic()
        while process.poll() is None:
            try:
                process.wait(timeout=3 if expected_exception else 15)
            except subprocess.TimeoutExpired:
                if expected_exception and expected_exception in log_path.read_text(encoding='utf-8', errors='replace'):
                    subprocess.run(['taskkill', '/PID', str(process.pid), '/T', '/F'], capture_output=True)
                    process.wait(timeout=10)
                    result = {'importFailed': True, 'exception': expected_exception, 'log': str(log_path)}
                    write(project.parent / (label + '.json'), result)
                    print('PASS captured Creator importer rejection:', label, flush=True)
                    return result
                print('Creator importing:', label, round(time.monotonic() - started), 's', flush=True)
                if time.monotonic() - started > 180:
                    subprocess.run(['taskkill', '/PID', str(process.pid), '/T', '/F'], capture_output=True)
                    raise TimeoutError(str(log_path))
    assert process.returncode == 0 and report.exists(), (process.returncode, log_path)
    result = read(report)
    assert 'fatal' not in result, result
    assert 'META_ORACLE_COMPLETE' in log_path.read_text(encoding='utf-8', errors='replace')
    write(project.parent / (label + '.json'), result)
    print('PASS real Creator importer:', label, flush=True)
    return result


def remap(value, mapping):
    if isinstance(value, dict):
        return {k: remap(v, mapping) for k, v in value.items()}
    if isinstance(value, list):
        return [remap(v, mapping) for v in value]
    if isinstance(value, str) and UUID.fullmatch(value):
        return mapping.setdefault(value, str(uuid.uuid4()))
    return value


def case_files(kind):
    base = CLIENT / ('UIAtlas2/RevivePanel' if kind == 'atlas' else 'Texture/18Congratulation/Img18Congratulation')
    extensions = ['.png', '.ktx'] + (['.plist', '.json'] if kind == 'atlas' else [])
    return base, extensions


def make_case(assets, name, kind, mutation):
    base, extensions = case_files(kind)
    directory = assets / name
    directory.mkdir(parents=True)
    mapping, metas = {}, {}
    for ext in extensions:
        shutil.copyfile(Path(str(base) + ext), directory / (base.name + ext))
        meta_path = Path(str(base) + ext + '.meta')
        if meta_path.exists():
            metas[base.name + ext + '.meta'] = remap(read(meta_path), mapping)
    original = copy.deepcopy(metas)
    png_meta = base.name + '.png.meta'
    frame_meta = base.name + ('.plist.meta' if kind == 'atlas' else '.png.meta')
    if mutation == 'missing_png_meta':
        del metas[png_meta]
    elif mutation == 'missing_png_uuid':
        del metas[png_meta]['uuid']
    elif mutation == 'missing_plist_meta':
        del metas[frame_meta]
    elif mutation == 'missing_plist_uuid':
        del metas[frame_meta]['uuid']
    elif mutation == 'missing_frame_uuid':
        del next(iter(metas[frame_meta]['subMetas'].values()))['uuid']
    elif mutation == 'conflicting_reference':
        if kind == 'atlas':
            metas[frame_meta]['rawTextureUuid'] = str(uuid.uuid4())
        for frame in metas[frame_meta]['subMetas'].values():
            frame['rawTextureUuid'] = str(uuid.uuid4())
    elif mutation == 'invalid_png_meta':
        metas[png_meta] = '{broken JSON'
    elif mutation == 'empty_png_uuid':
        metas[png_meta]['uuid'] = ''
    elif mutation == 'null_png_uuid':
        metas[png_meta]['uuid'] = None
    elif mutation == 'numeric_png_uuid':
        metas[png_meta]['uuid'] = 42
    elif mutation == 'array_submetas':
        metas[frame_meta]['subMetas'] = []
    elif mutation == 'all_meta_missing':
        metas = {}
    elif mutation == 'custom_fields':
        metas[png_meta]['customTextureField'] = 'keep'
        metas[frame_meta]['customAssetField'] = 'keep'
        next(iter(metas[frame_meta]['subMetas'].values()))['customFrameField'] = 'keep'
    return {'name': name, 'kind': kind, 'mutation': mutation, 'base': base.name,
            'original': original, 'mutated': metas, 'extensions': extensions}


def capture(out):
    project = out / 'creator'
    create_project(project)
    cases, actions = [], []
    mutations = ['existing', 'missing_png_meta', 'missing_png_uuid', 'missing_frame_uuid',
                 'conflicting_reference', 'invalid_png_meta', 'empty_png_uuid', 'null_png_uuid',
                 'array_submetas', 'all_meta_missing', 'custom_fields']
    for kind in ('atlas', 'texture'):
        kinds = mutations + (['missing_plist_meta', 'missing_plist_uuid'] if kind == 'atlas' else [])
        for mode in ('cold', 'warm'):
            for mutation in kinds:
                name = f'{mode}/{kind}/{mutation}'
                case = make_case(project / 'assets', name, kind, mutation)
                cases.append(case)
                initial = case['mutated'] if mode == 'cold' else case['original']
                for file, value in initial.items():
                    p = project / 'assets' / name / file
                    if isinstance(value, str):
                        p.write_text(value, encoding='utf-8')
                    else:
                        write(p, value)
                if mode == 'warm':
                    actions.append({'label': name, 'remove': [name + '/' + file for file in case['original'] if file not in case['mutated']],
                                    'write': {name + '/' + file: value for file, value in case['mutated'].items()},
                                    'touch': [name + '/' + case['base'] + ext for ext in case['extensions']],
                                    'refresh': name})
    write(out / 'cases.json', cases)
    write(project / 'oracle-actions.json', actions)
    first = run_creator(project, 'identity-matrix')
    write(project / 'oracle-actions.json', [])
    restarted = run_creator(project, 'restart')
    return first, restarted


def capture_lifecycle(out):
    project = out / 'lifecycle'
    create_project(project)
    tex = make_case(project / 'assets', 'Texture/Group', 'texture', 'existing')
    atlas_case = make_case(project / 'assets', 'UIAtlas2/Group', 'atlas', 'existing')
    for case in (tex, atlas_case):
        for file, meta in case['original'].items():
            write(project / 'assets' / case['name'] / file, meta)
    png = tex['name'] + '/' + tex['base'] + '.png'
    moved = tex['name'] + '/Renamed.png'
    plist_path = project / 'assets' / atlas_case['name'] / (atlas_case['base'] + '.plist')
    full = plistlib.loads(plist_path.read_bytes())
    removed_name = next(iter(full['frames']))
    reduced = copy.deepcopy(full)
    del reduced['frames'][removed_name]
    rel_plist = plist_path.relative_to(project / 'assets').as_posix()
    actions = [
        {'label': 'rename_texture', 'dbMove': [png, moved]},
        {'label': 'recreate_original', 'copy': [[moved, png]], 'refresh': tex['name']},
        {'label': 'rename_folder', 'dbMove': [tex['name'], 'Texture/MovedGroup']},
        {'label': 'delete_frame', 'write': {rel_plist: plistlib.dumps(reduced).decode('utf-8')}, 'refresh': atlas_case['name']},
        {'label': 'restore_frame', 'write': {rel_plist: plistlib.dumps(full).decode('utf-8')}, 'refresh': atlas_case['name']},
    ]
    write(project / 'oracle-actions.json', actions)
    data = run_creator(project, 'lifecycle')
    snap = data['snapshots']
    old = snap['startup'][png + '.meta']
    renamed = snap['rename_texture'][moved + '.meta']
    assert old['uuid'] == renamed['uuid']
    assert next(iter(old['subMetas'].values()))['uuid'] == next(iter(renamed['subMetas'].values()))['uuid']
    assert snap['recreate_original'][png + '.meta']['uuid'] != old['uuid']
    assert snap['startup'][tex['name'] + '.meta']['uuid'] == snap['rename_folder']['Texture/MovedGroup.meta']['uuid']
    original_atlas = snap['startup'][rel_plist + '.meta']
    restored = snap['restore_frame'][rel_plist + '.meta']
    assert removed_name not in snap['delete_frame'][rel_plist + '.meta']['subMetas']
    assert original_atlas['subMetas'][removed_name]['uuid'] != restored['subMetas'][removed_name]['uuid']
    print('PASS Creator rename preserves identities; recreated assets/removed frames get new identities', flush=True)


def capture_invalid_uuid(out):
    project = out / 'numeric-uuid'
    create_project(project)
    case = make_case(project / 'assets', 'Texture', 'texture', 'numeric_png_uuid')
    for file, meta in case['mutated'].items():
        write(project / 'assets/Texture' / file, meta)
    write(project / 'oracle-actions.json', [])
    result = run_creator(project, 'numeric-uuid', expected_exception='substring is not a function')
    assert result.get('importFailed'), result


def without_ids(value):
    if isinstance(value, dict):
        return {k: without_ids(v) for k, v in value.items() if k not in ('uuid', 'rawTextureUuid')}
    if isinstance(value, list):
        return [without_ids(v) for v in value]
    return value


def verify_geometry(out):
    from PIL import Image
    project = out / ('geometry-' + uuid.uuid4().hex[:6])
    create_project(project)
    cases = []
    definitions = [('grow', (1050, 478), 'custom', False), ('shrink', (50, 40), 'custom', False),
                   ('custom', (1050, 478), 'custom', True), ('clipped', (5, 5), 'custom', True),
                   ('clipped_xy', (2, 2), 'custom', True), ('auto', (100, 70), 'auto', False),
                   ('alpha_threshold', (4, 3), 'auto', False), ('transparent', (4, 3), 'auto', False),
                   ('none', (50, 40), 'none', True)]
    for name, size, trim, custom in definitions:
        case = make_case(project / 'assets', name, 'texture', 'existing')
        metas = copy.deepcopy(case['original'])
        frame = next(iter(metas[case['base'] + '.png.meta']['subMetas'].values()))
        frame['trimType'] = trim
        if custom:
            frame.update(width=8, height=6, trimX=3, trimY=4, borderLeft=12, borderRight=12, borderTop=10, borderBottom=10)
        for file, meta in metas.items():
            write(project / 'assets' / name / file, meta)
        png = project / 'assets' / name / (case['base'] + '.png')
        if name in ('alpha_threshold', 'transparent'):
            image = Image.new('RGBA', size, (0, 0, 0, 0))
            if name == 'alpha_threshold':
                image.putpixel((0, 0), (10, 20, 30, 1))
                image.putpixel((2, 1), (10, 20, 30, 2))
                image.putpixel((3, 2), (10, 20, 30, 255))
                frame['trimThreshold'] = 2
                write(project / 'assets' / name / (case['base'] + '.png.meta'), metas[case['base'] + '.png.meta'])
            image.save(png)
        else:
            with Image.open(png) as image:
                image.resize(size).save(png)
        cases.append((case, metas))
    write(project / 'oracle-actions.json', [])
    expected = run_creator(project, 'geometry')['snapshots']['startup']
    for case, metas in cases:
        for file, meta in metas.items():
            write(project / 'assets' / case['name'] / file, meta)
    run_driver(out, [{'kind': 'texture', 'base': str(project / 'assets' / c['name'] / c['base'])} for c, _ in cases], 'geometry')
    differences = []
    for case, _ in cases:
        relative = case['name'] + '/' + case['base'] + '.png.meta'
        actual = read(project / 'assets' / relative)
        if actual != expected[relative]:
            differences.append({'case': case['name'], 'cocos': expected[relative], 'tool': actual})
    write(out / 'geometry-differences.json', differences)
    assert not differences, out / 'geometry-differences.json'
    print('PASS nine real Creator trim/resize/border scenarios', flush=True)


def identity_outcomes(value, original, prefix=''):
    result = {}
    if isinstance(value, dict):
        for key, child in value.items():
            old = original.get(key) if isinstance(original, dict) else None
            if key == 'uuid':
                result[prefix + key] = ('preserved', child) if child == old else ('new-v4', uuid.UUID(child).version)
            elif key != 'rawTextureUuid':
                result.update(identity_outcomes(child, old, prefix + key + '/'))
    return result


def run_driver(out, requests, label):
    request_path = out / (label + '-requests.json')
    write(request_path, requests)
    result = subprocess.run([str(ROOT / 'gui_imgui/build/atlas_meta_parity_driver.exe'),
                             str(request_path.relative_to(ROOT))], cwd=ROOT, capture_output=True, timeout=90)
    text = result.stdout.decode('utf-8', errors='replace')
    (out / (label + '-driver.json')).write_text(text, encoding='utf-8')
    assert result.returncode == 0, (text, result.stderr.decode('utf-8', errors='replace'))


def verify_tool(out):
    cases, oracle = read(out / 'cases.json'), read(out / 'identity-matrix.json')
    project = out / ('tool-' + uuid.uuid4().hex[:6])
    create_project(project)
    for case in cases:
        directory = project / 'assets' / case['name']
        directory.mkdir(parents=True)
        source, _ = case_files(case['kind'])
        for ext in case['extensions']:
            shutil.copyfile(Path(str(source) + ext), directory / (case['base'] + ext))
        for file, value in case['original'].items():
            write(directory / file, value)
    requests = [{'base': str(project / 'assets' / c['name'] / c['base']), 'kind': c['kind']} for c in cases]
    run_driver(out, [r for r, c in zip(requests, cases) if c['name'].startswith('warm/')], 'seed')
    for case in cases:
        directory = project / 'assets' / case['name']
        for file in case['original']:
            (directory / file).unlink()
        for file, value in case['mutated'].items():
            if isinstance(value, str):
                (directory / file).write_text(value, encoding='utf-8')
            else:
                write(directory / file, value)
    run_driver(out, requests, 'import')
    run_driver(out, [{'kind': 'folder', 'base': str(project / 'assets' / c['name']), 'root': str(project / 'assets')} for c in cases], 'folders')
    differences, generated, generated_bytes = [], {}, {}
    for case in cases:
        name = case['name']
        expected = oracle['snapshots']['startup' if name.startswith('cold/') else name]
        for ext in case['extensions']:
            file = case['base'] + ext + '.meta'
            relative = name + '/' + file
            wanted, actual = expected[relative], read(project / 'assets' / relative)
            original = case['original'].get(file, {})
            if without_ids(wanted) != without_ids(actual):
                differences.append({'path': relative, 'kind': 'fields', 'cocos': without_ids(wanted), 'tool': without_ids(actual)})
            if identity_outcomes(wanted, original) != identity_outcomes(actual, original):
                differences.append({'path': relative, 'kind': 'identity', 'cocos': identity_outcomes(wanted, original), 'tool': identity_outcomes(actual, original)})
            png = read(project / 'assets' / name / (case['base'] + '.png.meta'))
            for frame in actual.get('subMetas', {}).values():
                assert frame.get('rawTextureUuid') == png['uuid'], relative
            if 'rawTextureUuid' in actual:
                assert actual['rawTextureUuid'] == png['uuid'], relative
            generated[relative] = actual
            generated_bytes[relative] = (project / 'assets' / relative).read_bytes()
    write(out / 'tool-differences.json', differences)
    for path in (project / 'assets').rglob('*.meta'):
        if Path(str(path)[:-5]).is_dir():
            relative = path.relative_to(project / 'assets').as_posix()
            generated[relative] = read(path)
            generated_bytes[relative] = path.read_bytes()
    write(project / 'oracle-actions.json', [])
    reimported = run_creator(project, 'tool-roundtrip')['snapshots']['startup']
    changed = {p: {'before': v, 'after': reimported.get(p)} for p, v in generated.items() if reimported.get(p) != v}
    write(out / 'tool-roundtrip-differences.json', changed)
    text_changed = [p for p, before in generated_bytes.items() if (project / 'assets' / p).read_bytes() != before]
    write(out / 'tool-roundtrip-text-differences.json', text_changed)
    write(out / 'tool-project.json', str(project))
    print('DIFFERENCES', len(differences), 'ROUNDTRIP', len(changed), 'TEXT', len(text_changed), 'FILES', len(generated_bytes), flush=True)
    assert not differences and not changed and not text_changed, (out / 'tool-differences.json', out / 'tool-roundtrip-differences.json', text_changed)
    # Real Creator library recovery, independent of the tool's own warm database.
    reference = out / ('database-reference-' + uuid.uuid4().hex[:6])
    create_project(reference)
    case = next(c for c in cases if c['name'] == 'warm/atlas/existing')
    source = out / 'creator/assets' / case['name']
    target = reference / 'assets' / case['name']
    shutil.copytree(source, target)
    (reference / 'library').mkdir()
    shutil.copyfile(out / 'creator/library/uuid-to-mtime.json', reference / 'library/uuid-to-mtime.json')
    expected_id = read(target / (case['base'] + '.png.meta'))['uuid']
    (target / (case['base'] + '.png.meta')).unlink()
    run_driver(out, [{'kind': 'atlas', 'base': str(target / case['base'])}], 'real-database-recovery')
    assert read(target / (case['base'] + '.png.meta'))['uuid'] == expected_id
    print('PASS recovered texture identity from the actual Creator database', flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--out', type=Path)
    parser.add_argument('--verify', action='store_true', help='Compare current tool with an already captured oracle')
    args = parser.parse_args()
    out = (args.out or ROOT / 'tests/out/cocos_meta_parity' / uuid.uuid4().hex[:8]).resolve()
    out.mkdir(parents=True, exist_ok=True)
    paths, svn, before = verify_sources()
    (out / 'svn-provenance.xml').write_text(svn, encoding='utf-8')
    write(out / 'source-hashes.json', before)
    print('OUTPUT', out, flush=True)
    try:
        if args.verify:
            verify_tool(out)
            verify_geometry(out)
        else:
            capture(out)
            capture_lifecycle(out)
            capture_invalid_uuid(out)
    finally:
        assert hashes(paths) == before, 'Production baseline changed'
    print('PASS production inputs unchanged', out, flush=True)


if __name__ == '__main__':
    main()
