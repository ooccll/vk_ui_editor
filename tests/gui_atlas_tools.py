"""Real packer/encoder and ImGui flows, with all game writes confined to a fixture."""
import argparse
import ctypes
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import plistlib
import shutil
import struct
import subprocess
from PIL import Image

from gui_workspace_tabs import click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'tests/out/gui_atlas_tools'
GAME = OUT / '中文工程'
TOOLS = GAME / 'tools/CocosCreator/project/Tools'
PROJECT = TOOLS.parent
MUI = GAME / 'client/mui'
SOURCE = OUT / '输入图片'
PREFABS = GAME / 'tools/CocosCreator/project/assets/Prefab'
REAL_TOOLS = Path('G:/HD/sword3-products/tools/CocosCreator/project/Tools')


def junction(link, target):
    if link.exists():
        assert link.resolve() == target.resolve(), (link, target)
        return
    context = os.environ.copy()
    context.update(PREFAB_ATLAS_TEST_LINK=str(link), PREFAB_ATLAS_TEST_TARGET=str(target))
    subprocess.run(['powershell', '-NoProfile', '-Command',
                    'New-Item -ItemType Junction -Path $env:PREFAB_ATLAS_TEST_LINK -Target $env:PREFAB_ATLAS_TEST_TARGET | Out-Null'],
                   env=context, check=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)


def fixture():
    for directory in [TOOLS, MUI / 'UIAtlas2/测试', MUI / 'Resource', MUI / 'Lua/Tab', SOURCE / '子目录', PREFABS]:
        directory.mkdir(parents=True, exist_ok=True)
    for root in [MUI / 'UIAtlas2', MUI / 'Resource', PROJECT / 'UIAtlas2', PROJECT / 'Resource']:
        root.mkdir(parents=True, exist_ok=True)
        assert root.resolve().is_relative_to(GAME.resolve())
        for file in root.rglob('*'):
            if file.is_file():
                assert file.resolve().is_relative_to(GAME.resolve())
                file.unlink()
    junction(TOOLS / 'TexturePacker', REAL_TOOLS / 'TexturePacker')
    junction(TOOLS / 'TexUnpacker', REAL_TOOLS / 'TexUnpacker')
    (PROJECT / 'UIAtlas2/测试').mkdir(parents=True, exist_ok=True)
    junction(TOOLS / 'Astcenc', REAL_TOOLS / 'Astcenc')
    index = TOOLS / 'SpriteNameToFile'
    index.mkdir(exist_ok=True)
    shutil.copyfile(REAL_TOOLS / 'SpriteNameToFile/SpriteNameToFile.exe', index / 'SpriteNameToFile.exe')
    (index / 'SpriteNameToFile.ini').write_text('../../../../../client/mui/Lua/Tab\n'
        '../../../../../client/mui/UIAtlas2\n../../../../../client/mui/Resource\n', encoding='utf-8')
    Image.new('RGBA', (13, 9), (225, 75, 20, 160)).save(SOURCE / '红色.png')
    Image.new('RGB', (16, 16), (20, 200, 40)).save(SOURCE / '绿色.png')
    Image.new('RGBA', (7, 11), (20, 60, 235, 255)).save(SOURCE / '子目录/蓝色.png')
    Image.new('RGBA', (7, 11), (20, 60, 235, 255)).save(SOURCE / '参考.png')
    return MUI / 'UIAtlas2/测试'


def run(exe, name, actions, frames=36, scale=1, state=None, env=None):
    script, report = OUT / (name + '_script.json'), OUT / (name + '.json')
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding='utf-8')
    args = [str(exe), '--prefab-root', str(PREFABS), '--no-auto-index', '--ui-scale', str(scale),
            '--shot', str(OUT / (name + '.png')), '--shot-frames', str(frames),
            '--edit-script', str(script), '--edit-report', str(report)]
    args += ['--state-file', str(state)] if state else ['--no-state']
    context = os.environ.copy()
    context['PREFAB_PREVIEW_ATLAS_TOOLS'] = str(TOOLS)
    context.update(env or {})
    p = subprocess.run(args, cwd=ROOT, env=context, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
    assert p.returncode == 0 and report.exists(), (name, p.returncode, p.stdout.decode('utf-8', errors='replace'))
    data = json.loads(report.read_text(encoding='utf-8'))
    assert not [event for event in data['events'] if event['error']], (name, data['events'])
    print('PASS', name, flush=True)
    return data


def setup(frame, output, inputs=None, pack=True, name='图集', ktx=True, recursive=False):
    return {'frame': frame, 'op': 'atlas-setup', 'output': str(output), 'pack': pack, 'name': name,
            'inputs': [str(p) for p in (inputs or [SOURCE / '红色.png', SOURCE / '绿色.png'])],
            'ktx': ktx, 'recursive': recursive}


def open_ktx_dialog(frame=7):
    # The standalone dialog remains available through the API, without a menu entry.
    return [{'frame': frame, 'op': 'atlas-command', 'command': 'atlas.configure',
             'parameters': {'pack': False}}]


def backend(exe, name, request, overwrite=False):
    return run(exe, name, [request, {'frame': 4, 'op': 'atlas-start', 'overwrite': overwrite},
                          {'frame': 7, 'op': 'atlas-wait'}], frames=12)['atlas']


def assert_pack_progress(state, complete=True):
    history = state['progressHistory']
    assert history and all(item['total'] == 6 for item in history), history
    done = [item['done'] for item in history]
    assert done[0] == 0 and done == sorted(done), history
    assert all(0 <= value <= 6 for value in done), history
    if complete:
        assert state['result']['ok'] and set(done) == set(range(7)), history
        assert done[-1] == 6 and history[-2]['stage'] == '校验图集映射', history
    else:
        assert not state['result']['ok'] and done[-1] < 6, history


def ktx(path, width, height):
    data = path.read_bytes()
    assert data[:12] == b'\xabKTX 11\xbb\r\n\x1a\n'
    header = struct.unpack_from('<13I', data, 12)
    assert header[0] == 0x04030201 and header[4] == 0x93B4
    assert header[6:8] == (width, height) and header[10:12] == (1, 1)
    start = 64 + header[12]
    payload, = struct.unpack_from('<I', data, start)
    assert payload == ((width + 5) // 6) * ((height + 5) // 6) * 16
    assert len(data) >= start + 4 + payload


def digest(paths):
    return {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in paths}


@contextmanager
def deny_replace(path):
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.CreateFileW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_uint32,
                                  ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p]
    kernel.CreateFileW.restype = ctypes.c_void_p
    kernel.CloseHandle.argtypes = [ctypes.c_void_p]
    handle = kernel.CreateFileW(str(path), 0x80000000, 1, None, 3, 0, None)
    assert handle != ctypes.c_void_p(-1).value, ctypes.get_last_error()
    try:
        yield
    finally:
        kernel.CloseHandle(handle)



def assert_open_button(data):
    path = data['controls']['##atlas-active-path']
    button = data['controls']['atlas-open-active-path']
    assert button[0] >= path[2] - 1, (path, button)
    assert abs(button[1] - path[1]) <= 1, (path, button)
    assert abs((button[3] - button[1]) - (path[3] - path[1])) <= 1, (path, button)
    assert abs((button[2] - button[0]) - (button[3] - button[1])) <= 1, (path, button)
    dialog = data['atlas']['dialogBounds']
    assert button[2] <= dialog[2], (button, dialog)
    assert not any(name.startswith('##atlas-target-') and name.endswith('-open') for name in data['controls'])



def assert_title_button(data, title, button):
    title_rect = data['controls'][title]
    button_rect = data['controls'][button]
    assert button_rect[0] >= title_rect[2] - 1, (title_rect, button_rect)
    assert button_rect[1] <= title_rect[1] + 1, (title_rect, button_rect)
    assert button_rect[3] >= title_rect[3] - 1, (title_rect, button_rect)
    assert abs((button_rect[2] - button_rect[0]) - (button_rect[3] - button_rect[1])) <= 1, button_rect
    assert button_rect[2] <= data['controls']['atlas-output-paths'][2], (button_rect, data['controls']['atlas-output-paths'])


def direct_file_picker_regression(exe):
    for texture in (False, True):
        target = (MUI / 'Texture' if texture else PROJECT / 'UIAtlas2') / '直接选择PNG'
        target.mkdir(parents=True, exist_ok=True)
        sources = [SOURCE / '红色.png', SOURCE / '绿色.png']
        destinations = [target / source.name for source in sources]
        for path in destinations:
            path.unlink(missing_ok=True)
        opening = [{'frame': 2, 'op': 'atlas-editor-open', 'directory': str(target)},
                   {'frame': 4, 'op': 'atlas-browser-wait'}]

        def choose(paths):
            return opening + [{'frame': 8, 'op': 'atlas-choice', 'paths': [str(p) for p in paths]}] + click(10, 'atlas-add-files')

        added = run(exe, f'direct_png_multiselect_{texture}', choose(sources), frames=24, scale=1.5 if texture else 1)
        assert all(destination.read_bytes() == source.read_bytes() for source, destination in zip(sources, destinations))
        assert added['atlas']['starts'] == 0 and not list(target.glob('*.ktx'))
        assert 'atlas-add-files' in added['controls']
        assert not {'atlas-add-file-choice', 'atlas-add-directory-choice', 'atlas-add-directory-help'} & added['controls'].keys()
        before = digest(destinations)
        cancelled = run(exe, f'direct_png_cancel_{texture}', choose([]), frames=24)
        assert digest(destinations) == before and cancelled['atlas']['starts'] == 0
        assert not cancelled['atlas']['error']

        Image.new('RGBA', (13, 9), (10, 20, 30, 255)).save(destinations[0])
        previous = destinations[0].read_bytes()
        confirm_key = 'texture-copy-overwrite' if texture else 'atlas-copy-overwrite'
        cancel_key = 'texture-copy-cancel' if texture else 'atlas-copy-skip'
        skipped = run(exe, f'direct_png_overwrite_cancel_{texture}', choose(sources[:1]) + click(18, cancel_key), frames=26)
        assert destinations[0].read_bytes() == previous and skipped['atlas']['starts'] == 0
        overwritten = run(exe, f'direct_png_overwrite_accept_{texture}', choose(sources[:1]) + click(18, confirm_key), frames=26)
        assert destinations[0].read_bytes() == sources[0].read_bytes()
        assert overwritten['atlas']['starts'] == 0 and not list(target.glob('*.ktx'))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, default=ROOT / 'gui_imgui/build/vk_ui_editor_debug.exe')
    exe = parser.parse_args().exe.resolve()
    output = fixture()
    # Repeated runs replace only test outputs; game data outside this fixture is never modified.
    for path in output.iterdir():
        if path.is_file() and path.suffix in ('.png', '.plist', '.json', '.ktx'):
            path.unlink()

    menu = run(exe, 'menu_items', click(3, 'menu-atlas'), frames=12)
    assert {'menu-atlas-pack', 'menu-atlas-refresh'} <= menu['controls'].keys()
    assert 'menu-atlas-ktx' not in menu['controls']
    opened = run(exe, 'pack_dialog', click(3, 'menu-atlas') + click(7, 'menu-atlas-pack'), frames=14)
    assert opened['atlas']['open'] and opened['atlas']['pack'] and opened['atlas']['ktx']
    assert 'atlas-with-ktx' not in opened['controls']
    assert_open_button(opened)
    assert Path(opened['atlas']['output']) == MUI / 'UIAtlas2'
    assert opened['atlas']['starts'] == 0
    resized = run(exe, 'pack_dialog_resized', click(3, 'menu-atlas') + click(7, 'menu-atlas-pack') + [
        {'frame': 9, 'op': 'window-size', 'name': '打包图集', 'width': 980, 'height': 720},
        {'frame': 10, 'op': 'window-size', 'name': '打包图集', 'width': 1600, 'height': 900},
    ], frames=16)
    bounds = resized['atlas']['dialogBounds']
    assert abs(bounds[2] - bounds[0] - 1600) <= 1, bounds
    assert abs(bounds[3] - bounds[1] - 900) <= 1, bounds
    assert resized['controls']['atlas-close'][1] > resized['controls']['atlas-directory-tree'][3]
    narrow = run(exe, 'pack_dialog_narrow', click(3, 'menu-atlas') + click(7, 'menu-atlas-pack') + [
        {'frame': 10, 'op': 'window-size', 'name': '打包图集', 'width': 980, 'height': 720},
    ], frames=16)
    assert_open_button(narrow)
    assert narrow['controls']['##atlas-active-path'][2] < opened['controls']['##atlas-active-path'][2]
    path_layout = run(exe, 'pack_path_layout', click(3, 'menu-atlas') + click(7, 'menu-atlas-pack') + [
        {'frame': 10, 'op': 'atlas-select-dir', 'path': str(PROJECT / 'UIAtlas2' / '测试')},
        {'frame': 12, 'op': 'atlas-add-files', 'paths': [str(SOURCE / '红色.png')]},
    ], frames=18)
    assert {'atlas-output-paths', 'atlas-output-path-title'} <= path_layout['controls'].keys()
    assert 'atlas-source-directory-title' not in path_layout['controls']
    assert path_layout['controls']['atlas-output-paths'][3] < path_layout['controls']['atlas-close'][1]
    assert_title_button(path_layout, 'atlas-output-path-title', 'atlas-open-output-directory')
    preview = path_layout['atlas']['preview']
    source = Path(preview['source_directory'])
    product = Path(preview['targets'][0]).parent
    removed = MUI / 'UIAtlas2' / '测试'
    if removed.exists():
        shutil.rmtree(removed)
    before_pack = run(exe, 'pack_product_missing', click(3, 'menu-atlas') + click(7, 'menu-atlas-pack') + [
        {'frame': 10, 'op': 'atlas-select-dir', 'path': str(PROJECT / 'UIAtlas2' / '测试')},
        {'frame': 12, 'op': 'atlas-add-files', 'paths': [str(SOURCE / '绿色.png')]},
    ] + click(24, 'atlas-open-output-directory'), frames=28)
    assert before_pack['events'][-2]['op'] == 'click'
    assert before_pack['atlas']['starts'] == 0
    assert Path(before_pack['atlas']['lastExplorerPath']).resolve() == (MUI / 'UIAtlas2').resolve()
    removed.mkdir(parents=True, exist_ok=True)
    assert len({Path(item).parent.resolve() for item in preview['targets']}) == 1

    selected_file = run(exe, 'pack_open_existing_file', click(3, 'menu-atlas') + click(7, 'menu-atlas-pack') + [
        {'frame': 10, 'op': 'atlas-select-dir', 'path': str(PROJECT / 'UIAtlas2/测试')},
        # Select a real item in this directory; an unrelated external PNG is
        # correctly cleared when an asynchronous directory scan finishes.
        {'frame': 14, 'op': 'atlas-select-image', 'path': str(PROJECT / 'UIAtlas2/测试/绿色.png')},
    ] + click(20, 'atlas-open-active-path'), frames=24)
    assert Path(selected_file['atlas']['lastExplorerPath']).resolve() == (PROJECT / 'UIAtlas2/测试/绿色.png').resolve()
    # Source actions live in the right half of the thumbnail pane, the detail panel
    # receives the reclaimed status rows, and the footer shares the button row.
    thumbnails = path_layout['controls']['atlas-editor-thumbnails']
    rect = path_layout['controls']['atlas-add-files']
    assert thumbnails[0] <= rect[0] and rect[2] <= thumbnails[2], ('atlas-add-files', rect, thumbnails)
    assert thumbnails[1] <= rect[1] and rect[3] <= thumbnails[3], ('atlas-add-files', rect, thumbnails)
    assert rect[0] > (thumbnails[0] + thumbnails[2]) / 2, ('atlas-add-files', rect, thumbnails)
    assert not any('paste' in name.lower() for name in path_layout['controls'])
    assert 'atlas-add-directory' not in path_layout['controls']

    direct_file_picker_regression(exe)

    # Directory drops retain recursive import without a directory picker menu.
    recursive_target = PROJECT / 'UIAtlas2' / '递归导入'
    recursive_target.mkdir(parents=True, exist_ok=True)
    recursive_source = OUT / '目录拖放源'
    (recursive_source / '子目录').mkdir(parents=True, exist_ok=True)
    for name in ('红色.png', '绿色.png', '子目录/蓝色.png'):
        shutil.copyfile(SOURCE / name, recursive_source / name)
    recursive_import = run(exe, 'pack_add_directory_from_drop', click(3, 'menu-atlas') +
                           click(7, 'menu-atlas-pack') + [
                               {'frame': 10, 'op': 'atlas-select-dir',
                                'path': str(recursive_target)},
                               {'frame': 12, 'op': 'atlas-browser-wait'},
                               {'frame': 14, 'op': 'drop-files', 'target': 'atlas-editor-thumbnails',
                                'paths': [str(recursive_source)]},
                           ], frames=22)
    imported = {path.name for path in recursive_target.glob('*.png')}
    assert {'红色.png', '绿色.png', '蓝色.png'} <= imported
    output_paths = path_layout['controls']['atlas-output-paths']
    assert 160 < output_paths[3] - output_paths[1] < 205, output_paths
    dialog = path_layout['atlas']['dialogBounds']
    assert dialog[3] - path_layout['controls']['atlas-start'][3] < 30, (dialog, path_layout['controls']['atlas-start'])
    # Centering follows the main window size instead of staying at the first position.
    recentered = run(exe, 'pack_dialog_recenter', click(3, 'menu-atlas') + click(7, 'menu-atlas-pack') + [
        {'frame': 10, 'op': 'viewport-size', 'width': 1200, 'height': 700},
    ], frames=18)
    bounds = recentered['atlas']['dialogBounds']
    assert abs((bounds[0] + bounds[2]) / 2 - 600) <= 2, bounds
    assert abs((bounds[1] + bounds[3]) / 2 - 350) <= 2, bounds
    for scale in [1.5, 2]:
        opened = run(exe, 'pack_dialog_dpi_' + str(scale), click(3, 'menu-atlas') + click(7, 'menu-atlas-pack'), frames=14, scale=scale)
        assert opened['atlas']['open'] and 'atlas-start' in opened['controls']
        assert opened['controls']['atlas-start'][3] < Image.open(OUT / ('pack_dialog_dpi_' + str(scale) + '.png')).height

    early = run(exe, 'selection_does_not_generate', [setup(2, output, name='确认前')], frames=10)
    assert early['atlas']['preview']['count'] == 2 and early['atlas']['starts'] == 0
    assert not (output / '确认前.png').exists()
    assert not (PROJECT / 'UIAtlas2/测试/确认前').exists()

    packed = backend(exe, 'pack_real_tools', setup(2, output, name='新图集'))
    assert packed['result']['ok'], packed['result']
    assert_pack_progress(packed)
    assert packed['result']['completed'] == 2, packed['result']
    base = output / '新图集'
    sheet = Image.open(base.with_suffix('.png')).convert('RGBA')
    plist = plistlib.loads(base.with_suffix('.plist').read_bytes())
    entries = json.loads(base.with_suffix('.json').read_text(encoding='utf-8'))
    assert plist['metadata']['textureFileName'] == '新图集.png'
    assert len(entries) == len(plist['frames']) == 2
    for entry in entries:
        assert entry['name'].startswith('UIAtlas2_测试_新图集_')
        original = SOURCE / entry['name'].removeprefix('UIAtlas2_测试_新图集_')
        source = Image.open(original).convert('RGBA')
        rect = entry['rect']
        cropped = sheet.crop((rect['x'], rect['y'], rect['x'] + rect['w'], rect['y'] + rect['h']))
        assert cropped.tobytes() == source.tobytes(), entry
        assert entry['originalSize'] == {'w': source.width, 'h': source.height}
        assert entry['offset'] == {'x': 0, 'y': 0} and not entry['rotated']
    ktx(base.with_suffix('.ktx'), sheet.width, sheet.height)
    pack_metas = {ext: Path(str(base) + ext) for ext in ('.png.meta', '.plist.meta', '.json.meta', '.ktx.meta')}
    assert all(path.is_file() for path in pack_metas.values()), pack_metas
    png_meta = json.loads(pack_metas['.png.meta'].read_text(encoding='utf-8'))
    plist_meta = json.loads(pack_metas['.plist.meta'].read_text(encoding='utf-8'))
    json_meta = json.loads(pack_metas['.json.meta'].read_text(encoding='utf-8'))
    ktx_meta = json.loads(pack_metas['.ktx.meta'].read_text(encoding='utf-8'))
    assert png_meta['importer'] == 'texture' and png_meta['type'] == 'raw'
    assert (png_meta['width'], png_meta['height']) == sheet.size
    assert png_meta['wrapMode'] == 'clamp' and png_meta['filterMode'] == 'bilinear'
    assert png_meta['platformSettings'] == {} and png_meta['subMetas'] == {}
    assert plist_meta['rawTextureUuid'] == png_meta['uuid'] and plist_meta['size'] == {'width': sheet.width, 'height': sheet.height}
    assert set(plist_meta['subMetas']) == {entry['name'] for entry in entries}
    assert json_meta['importer'] == 'json' and ktx_meta['importer'] == 'asset'
    assert len({png_meta['uuid'], plist_meta['uuid'], json_meta['uuid'], ktx_meta['uuid']}) == 4
    folder_meta = Path(str(output) + '.meta')
    assert folder_meta.is_file()
    assert json.loads(folder_meta.read_text(encoding='utf-8'))['importer'] == 'folder'
    assert not (MUI / 'UIAtlas2.meta').exists()
    index_path = MUI / 'Lua/Tab/UISpriteNameToFileTab.lua'
    index_text = index_path.read_text(encoding='utf-8')
    assert 'UIAtlas2/测试/新图集.' in index_text
    assert all(entry['name'] in index_text for entry in entries)
    source_dir = PROJECT / 'UIAtlas2/测试/新图集'
    for name in ['红色.png', '绿色.png']:
        assert (source_dir / name).read_bytes() == (SOURCE / name).read_bytes()
        assert str((source_dir / name).resolve()) in [str(Path(p)) for p in packed['result']['outputs']]
    (source_dir / '保留.txt').write_bytes(b'unrelated file')
    (source_dir / '红色.png.meta').write_bytes(b'existing meta')

    forced = backend(exe, 'legacy_false_still_generates_ktx', setup(2, output, name='固定压缩', ktx=False))
    assert forced['result']['ok'] and (output / '固定压缩.ktx').exists()
    updated = backend(exe, 'always_refresh_existing_ktx', setup(2, output, name='新图集', ktx=False), overwrite=True)
    assert updated['result']['ok']
    assert (source_dir / '保留.txt').read_bytes() == b'unrelated file'
    assert (source_dir / '红色.png.meta').read_bytes() == b'existing meta'
    old = digest([base.with_suffix(ext) for ext in ['.png', '.plist', '.json', '.ktx']] +
                 [index_path] + list(source_dir.iterdir()))

    # The original indexer rejects malformed JSON. Publication must restore every previous file.
    malformed = MUI / 'Resource/坏数据.json'
    malformed.write_text('{broken', encoding='utf-8')
    failed = backend(exe, 'index_failure_rollback', setup(2, output, name='新图集'), overwrite=True)
    assert not failed['result']['ok'] and '退出码' in failed['result']['error'], failed
    assert_pack_progress(failed, complete=False)
    assert digest([Path(p) for p in old]) == old
    malformed.unlink()

    # A real process that cannot encode validates failure before either side is published.
    failed_tools = PROJECT / '失败Tools'
    failed_tools.mkdir(exist_ok=True)
    junction(failed_tools / 'TexturePacker', REAL_TOOLS / 'TexturePacker')
    (failed_tools / 'SpriteNameToFile').mkdir(exist_ok=True)
    for name in ['SpriteNameToFile.exe', 'SpriteNameToFile.ini']:
        shutil.copyfile(TOOLS / 'SpriteNameToFile' / name, failed_tools / 'SpriteNameToFile' / name)
    (failed_tools / 'Astcenc').mkdir(exist_ok=True)
    for name in ['astcenc-avx2.exe', 'astcenc-sse2.exe']:
        shutil.copyfile(Path(os.environ['SystemRoot']) / 'System32/where.exe', failed_tools / 'Astcenc' / name)
    bad_encoder = run(exe, 'encoder_failure_keeps_all_outputs', [setup(2, output, name='新图集'),
        {'frame': 4, 'op': 'atlas-start', 'overwrite': True}, {'frame': 7, 'op': 'atlas-wait'}], frames=12,
        env={'PREFAB_PREVIEW_ATLAS_TOOLS': str(failed_tools)})['atlas']
    assert not bad_encoder['result']['ok'], bad_encoder
    assert digest([Path(p) for p in old]) == old
    for name in ['astcenc-avx2.exe', 'astcenc-sse2.exe']:
        (failed_tools / 'Astcenc' / name).unlink()
    no_encoder = run(exe, 'encoder_required_even_with_legacy_false', [setup(2, output, ktx=False)], frames=10,
        env={'PREFAB_PREVIEW_ATLAS_TOOLS': str(failed_tools)})['atlas']
    assert not no_encoder['preview']['ok'] and '缺少工具文件' in no_encoder['preview']['error']

    # A sharing violation on a source copy must restore game outputs, earlier source copies and index.
    changed = OUT / '更新输入'
    changed.mkdir(exist_ok=True)
    for name in ['红色.png', '绿色.png']:
        Image.new('RGBA', (19, 12), (12, 98, 42, 210)).save(changed / name)
    with deny_replace(source_dir / '绿色.png'):
        failed = backend(exe, 'source_copy_failure_rolls_back_pack',
                         setup(2, output, [changed], name='新图集'), overwrite=True)
        assert not failed['result']['ok'] and '无法发布' in failed['result']['error'], failed
    assert digest([Path(p) for p in old]) == old

    in_place = backend(exe, 'pack_sources_already_in_place',
                       setup(2, output, [source_dir / '红色.png', source_dir / '绿色.png'], name='新图集'), overwrite=True)
    assert in_place['result']['ok'], in_place
    assert not any(Path(p).parent == source_dir for p in in_place['preview']['existing'])
    old = digest([Path(p) for p in old])

    # A lock held by another process blocks the whole atlas/index transaction.
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.CreateMutexW.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_wchar_p]
    kernel.CreateMutexW.restype = ctypes.c_void_p
    kernel.ReleaseMutex.argtypes = [ctypes.c_void_p]
    kernel.CloseHandle.argtypes = [ctypes.c_void_p]
    mutex_key = hashlib.sha256(str(index_path.resolve()).lower().encode('utf-8')).hexdigest()
    handle = kernel.CreateMutexW(None, True, 'Local\\PrefabAtlas-' + mutex_key)
    assert handle
    try:
        locked = backend(exe, 'concurrent_index_lock', setup(2, output, name='并发锁', ktx=False))
        assert not locked['result']['ok'] and '另一工具窗口' in locked['result']['error'], locked
        assert digest([Path(p) for p in old]) == old and not (output / '并发锁.png').exists()
    finally:
        kernel.ReleaseMutex(handle)
        kernel.CloseHandle(handle)

    outside = backend(exe, 'reject_non_game_output', setup(2, OUT, name='非法位置'))
    assert outside['starts'] == 0 and '只能保存' in outside['preview']['error']
    collision = SOURCE / '重名'
    collision.mkdir(exist_ok=True)
    shutil.copyfile(SOURCE / '红色.png', collision / '红色.png')
    duplicate = backend(exe, 'duplicate_sprite_names', setup(2, output, [SOURCE / '红色.png', collision / '红色.png']))
    assert duplicate['starts'] == 0 and '名称冲突' in duplicate['preview']['error']
    duplicate_file = backend(exe, 'same_file_is_deduplicated', setup(2, output, [SOURCE / '绿色.png', SOURCE / '绿色.png'], name='去重', ktx=False))
    assert duplicate_file['result']['ok'] and duplicate_file['preview']['count'] == 1
    same_pixels = backend(exe, 'identical_pixels_keep_both_names', setup(2, output,
        [SOURCE / '子目录/蓝色.png', SOURCE / '参考.png'], name='相同像素', ktx=False))
    assert same_pixels['result']['ok'], same_pixels
    assert len(json.loads((output / '相同像素.json').read_text(encoding='utf-8'))) == 2
    oversized = SOURCE / '超大.png'
    Image.new('RGB', (2050, 1), (35, 90, 105)).save(oversized)
    too_big = backend(exe, 'atlas_size_limit', setup(2, output, [oversized], name='超大', ktx=False))
    assert not too_big['result']['ok'] and not (output / '超大.png').exists()
    oversized.unlink()

    resource_pack = backend(exe, 'pack_resource_atlas', setup(2, MUI / 'Resource', name='资源图集'))
    assert resource_pack['result']['ok'], resource_pack
    assert (PROJECT / 'Resource/资源图集/红色.png').read_bytes() == (SOURCE / '红色.png').read_bytes()
    assert not any((MUI / 'Resource').glob('资源图集.*.meta')) and not (MUI / 'Resource.meta').exists()
    escape = OUT / '越界目标'
    escape.mkdir(exist_ok=True)
    source_link = PROJECT / 'Resource/越界'
    junction(source_link, escape)
    try:
        escaped = backend(exe, 'reject_source_junction_escape', setup(2, MUI / 'Resource', name='越界'))
        assert escaped['starts'] == 0 and '超出' in escaped['preview']['error'], escaped
    finally:
        os.rmdir(source_link)
    for invalid in [OUT, output, PROJECT / 'Resource']:
        rejected = backend(exe, 'reject_ktx_' + invalid.name, setup(2, invalid, pack=False))
        assert rejected['starts'] == 0 and '只能保存' in rejected['preview']['error'], rejected
    ktx_dialog = run(exe, 'ktx_default_directory', open_ktx_dialog(), frames=14)
    assert Path(ktx_dialog['atlas']['output']) == MUI / 'Resource'

    overlap = PROJECT / 'Resource/嵌套输入'
    (overlap / '子目录').mkdir(parents=True, exist_ok=True)
    shutil.copyfile(SOURCE / '红色.png', overlap / '红色.png')
    shutil.copyfile(SOURCE / '绿色.png', overlap / '子目录/红色.png')
    overlap_output = MUI / 'Resource/嵌套输入/子目录'
    overlap_output.mkdir(parents=True, exist_ok=True)
    overlap_before = digest([overlap / '红色.png', overlap / '子目录/红色.png'])
    rejected = backend(exe, 'reject_copy_overlapping_another_input',
                       setup(2, overlap_output, [overlap], pack=False, recursive=True), overwrite=True)
    assert rejected['starts'] == 0 and '覆盖另一张输入图片' in rejected['preview']['error'], rejected
    assert digest([Path(p) for p in overlap_before]) == overlap_before

    batch = MUI / 'Resource/指定KTX目录'
    batch.mkdir(exist_ok=True)
    for p in batch.rglob('*.ktx'):
        p.unlink()
    converted = backend(exe, 'ktx_multiple_files', setup(2, batch, pack=False))
    assert converted['result']['ok'] and converted['result']['completed'] == 2
    ktx(batch / '红色.ktx', 13, 9)
    ktx(batch / '绿色.ktx', 16, 16)
    assert not (SOURCE / '红色.ktx').exists()
    batch_sources = PROJECT / 'Resource/指定KTX目录'
    for name in ['红色.png', '绿色.png']:
        assert (batch_sources / name).read_bytes() == (SOURCE / name).read_bytes()
    before_pair = digest([batch / '绿色.ktx', batch_sources / '绿色.png'])
    with deny_replace(batch_sources / '绿色.png'):
        failed_pair = backend(exe, 'source_copy_failure_rolls_back_ktx',
                              setup(2, batch, [changed / '绿色.png'], pack=False), overwrite=True)
        assert failed_pair['result']['failed'] == 1 and not failed_pair['result']['ok'], failed_pair
    assert digest([Path(p) for p in before_pair]) == before_pair
    in_place = backend(exe, 'ktx_source_already_in_place',
                       setup(2, batch, [batch_sources / '绿色.png'], pack=False), overwrite=True)
    assert in_place['result']['ok'] and len(in_place['preview']['existing']) == 1, in_place
    # Use a clean folder to distinguish recursive inclusion and preserved directory hierarchy.
    tree = OUT / '目录输入'
    (tree / '一级').mkdir(parents=True, exist_ok=True)
    shutil.copyfile(SOURCE / '红色.png', tree / '红色.png')
    shutil.copyfile(SOURCE / '子目录/蓝色.png', tree / '一级/蓝色.png')
    shallow = backend(exe, 'ktx_directory_shallow', setup(2, batch, [tree], pack=False), overwrite=True)
    assert shallow['result']['completed'] == 1 and not (batch / '一级/蓝色.ktx').exists()
    recursive = backend(exe, 'ktx_directory_recursive', setup(2, batch, [tree], pack=False, recursive=True), overwrite=True)
    assert recursive['result']['ok'] and recursive['result']['completed'] == 2
    ktx(batch / '一级/蓝色.ktx', 7, 11)
    assert (batch_sources / '一级/蓝色.png').read_bytes() == (tree / '一级/蓝色.png').read_bytes()

    broken = tree / '坏图片.png'
    broken.write_bytes(b'not a PNG')
    (batch / '坏图片.ktx').write_bytes(b'keep old output')
    partial = backend(exe, 'ktx_partial_failure', setup(2, batch, [tree], pack=False), overwrite=True)
    assert not partial['result']['ok'] and partial['result']['failed'] == 1 and partial['result']['completed'] == 1
    assert (batch / '坏图片.ktx').read_bytes() == b'keep old output'
    broken.unlink()

    # Exercise native picker return values and the actual confirmation button.
    fresh = MUI / 'Resource/界面保存目录'
    fresh.mkdir(exist_ok=True)
    (fresh / '绿色.ktx').unlink(missing_ok=True)
    ui_actions = open_ktx_dialog() + [
        {'frame': 10, 'op': 'atlas-choice', 'paths': [str(SOURCE / '绿色.png')]},
    ] + click(12, 'atlas-add-files') + [
        {'frame': 16, 'op': 'atlas-choice', 'paths': [str(fresh)]},
    ] + click(18, 'atlas-output-folder')
    selected = run(exe, 'ktx_ui_before_confirmation', ui_actions, frames=25)
    assert selected['atlas']['preview']['count'] == 1 and selected['atlas']['starts'] == 0
    assert not (fresh / '绿色.ktx').exists()
    assert not (PROJECT / 'Resource/界面保存目录/绿色.png').exists()
    generated = run(exe, 'ktx_ui_confirmation', ui_actions + click(23, 'atlas-start') + [{'frame': 27, 'op': 'atlas-wait'}], frames=33)
    assert generated['atlas']['result']['ok'] and generated['atlas']['output'] == str(fresh)
    ktx(fresh / '绿色.ktx', 16, 16)
    # Counts are available before the output directory is selected.
    before_output = run(exe, 'count_before_output_selection', [action for action in ui_actions if action['frame'] < 16], frames=17)
    assert before_output['atlas']['inventory']['count'] == 1 and before_output['atlas']['starts'] == 0
    # Existing output requires the separate overwrite confirmation, and cancelling leaves it unchanged.
    before = (fresh / '绿色.ktx').read_bytes()
    confirm = run(exe, 'ktx_ui_overwrite_cancel', ui_actions + click(23, 'atlas-start') + click(28, 'atlas-overwrite-cancel'), frames=34)
    assert confirm['atlas']['starts'] == 0 and (fresh / '绿色.ktx').read_bytes() == before
    overwrite = run(exe, 'ktx_ui_overwrite_accept', ui_actions + click(23, 'atlas-start') + click(28, 'atlas-overwrite') + [{'frame': 32, 'op': 'atlas-wait'}], frames=38)
    assert overwrite['atlas']['result']['ok']
    session = OUT / 'session.json'
    run(exe, 'save_output_preference', ui_actions + [{'frame': 23, 'op': 'save-session'}], frames=28, state=session)
    assert json.loads(session.read_text(encoding='utf-8'))['atlas_tools']['ktx_directory'] == str(fresh)
    restored = run(exe, 'restore_output_preference', open_ktx_dialog(), frames=14, state=session)
    assert restored['atlas']['output'] == str(fresh)
    data = json.loads(session.read_text(encoding='utf-8'))
    data['atlas_tools']['ktx_directory'] = str(output)
    data['atlas_tools']['pack_directory'] = str(OUT)
    session.write_text(json.dumps(data, ensure_ascii=False), encoding='utf-8')
    reset = run(exe, 'invalid_ktx_preference_uses_resource', open_ktx_dialog(), frames=14, state=session)
    assert Path(reset['atlas']['output']) == MUI / 'Resource'
    reset = run(exe, 'invalid_pack_preference_uses_uiatlas2', click(3, 'menu-atlas') + click(7, 'menu-atlas-pack'), frames=14, state=session)
    assert Path(reset['atlas']['output']) == MUI / 'UIAtlas2'
    noise = SOURCE / '取消测试.png'
    Image.effect_noise((512, 512), 60).convert('RGBA').save(noise)
    cancel_dir = MUI / 'Resource/取消输出'
    cancel_dir.mkdir(exist_ok=True)
    old_ktx = cancel_dir / '取消测试.ktx'
    old_ktx.write_bytes(b'previous KTX')
    cancelled = run(exe, 'cancel_encoder_keeps_old_output', [setup(2, cancel_dir, [noise], pack=False),
        {'frame': 4, 'op': 'atlas-start', 'overwrite': True}, {'frame': 6, 'op': 'wait', 'ms': 100},
        {'frame': 7, 'op': 'atlas-cancel'}, {'frame': 9, 'op': 'atlas-wait'}], frames=13)['atlas']
    assert cancelled['result'].get('cancelled') and cancelled['result']['remaining'] == 1, cancelled
    assert old_ktx.read_bytes() == b'previous KTX'
    assert not (PROJECT / 'Resource/取消输出/取消测试.png').exists()
    noise.unlink()
    missing = run(exe,
        'missing_tool_config', [setup(2, output), {'frame': 4, 'op': 'atlas-start'}], frames=10,
        env={'PREFAB_PREVIEW_ATLAS_TOOLS': str(OUT / '不存在的Tools')})['atlas']
    assert missing['starts'] == 0 and not missing['preview']['ok']
    print('All atlas and KTX checks passed.', flush=True)


if __name__ == '__main__':
    main()
