"""Real packer/encoder and ImGui flows, with all game writes confined to a fixture."""
import argparse
import ctypes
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
    junction(TOOLS / 'TexturePacker', REAL_TOOLS / 'TexturePacker')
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


def backend(exe, name, request, overwrite=False):
    return run(exe, name, [request, {'frame': 4, 'op': 'atlas-start', 'overwrite': overwrite},
                          {'frame': 7, 'op': 'atlas-wait'}], frames=12)['atlas']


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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, default=ROOT / 'gui_imgui/build/prefab_gui_imgui.exe')
    exe = parser.parse_args().exe.resolve()
    output = fixture()
    # Repeated runs replace only test outputs; game data outside this fixture is never modified.
    for path in output.iterdir():
        if path.is_file() and path.suffix in ('.png', '.plist', '.json', '.ktx'):
            path.unlink()

    menu = run(exe, 'menu_items', click(3, 'menu-atlas'), frames=12)
    assert {'menu-atlas-pack', 'menu-atlas-ktx'} <= menu['controls'].keys()
    opened = run(exe, 'pack_dialog', click(3, 'menu-atlas') + click(7, 'menu-atlas-pack'), frames=14)
    assert opened['atlas']['open'] and opened['atlas']['pack'] and opened['atlas']['ktx']
    assert opened['atlas']['starts'] == 0
    for scale in [1.5, 2]:
        opened = run(exe, 'pack_dialog_dpi_' + str(scale), click(3, 'menu-atlas') + click(7, 'menu-atlas-pack'), frames=14, scale=scale)
        assert opened['atlas']['open'] and 'atlas-start' in opened['controls']
        assert opened['controls']['atlas-start'][3] < Image.open(OUT / ('pack_dialog_dpi_' + str(scale) + '.png')).height

    early = run(exe, 'selection_does_not_generate', [setup(2, output, name='确认前')], frames=10)
    assert early['atlas']['preview']['count'] == 2 and early['atlas']['starts'] == 0
    assert not (output / '确认前.png').exists()

    packed = backend(exe, 'pack_real_tools', setup(2, output, name='新图集'))
    assert packed['result']['ok'], packed['result']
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
    index_path = MUI / 'Lua/Tab/UISpriteNameToFileTab.lua'
    index_text = index_path.read_text(encoding='utf-8')
    assert 'UIAtlas2/测试/新图集.' in index_text
    assert all(entry['name'] in index_text for entry in entries)

    no_ktx = backend(exe, 'pack_without_ktx', setup(2, output, name='不压缩', ktx=False))
    assert no_ktx['result']['ok'] and not (output / '不压缩.ktx').exists()
    old = digest([base.with_suffix(ext) for ext in ['.png', '.plist', '.json', '.ktx']] + [index_path])
    stale = backend(exe, 'prevent_stale_ktx', setup(2, output, name='新图集', ktx=False), overwrite=True)
    assert stale['starts'] == 0 and not stale['preview']['ok'] and 'KTX' in stale['preview']['error']
    assert digest([Path(p) for p in old]) == old

    # The original indexer rejects malformed JSON. Publication must restore every previous file.
    malformed = MUI / 'Resource/坏数据.json'
    malformed.write_text('{broken', encoding='utf-8')
    failed = backend(exe, 'index_failure_rollback', setup(2, output, name='新图集'), overwrite=True)
    assert not failed['result']['ok'] and '退出码' in failed['result']['error'], failed
    assert digest([Path(p) for p in old]) == old
    malformed.unlink()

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

    batch = OUT / '指定KTX目录'
    batch.mkdir(exist_ok=True)
    for p in batch.rglob('*.ktx'):
        p.unlink()
    converted = backend(exe, 'ktx_multiple_files', setup(2, batch, pack=False))
    assert converted['result']['ok'] and converted['result']['completed'] == 2
    ktx(batch / '红色.ktx', 13, 9)
    ktx(batch / '绿色.ktx', 16, 16)
    assert not (SOURCE / '红色.ktx').exists()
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

    broken = tree / '坏图片.png'
    broken.write_bytes(b'not a PNG')
    (batch / '坏图片.ktx').write_bytes(b'keep old output')
    partial = backend(exe, 'ktx_partial_failure', setup(2, batch, [tree], pack=False), overwrite=True)
    assert not partial['result']['ok'] and partial['result']['failed'] == 1 and partial['result']['completed'] == 1
    assert (batch / '坏图片.ktx').read_bytes() == b'keep old output'
    broken.unlink()

    # Exercise native picker return values and the actual confirmation button.
    fresh = OUT / '界面保存目录'
    fresh.mkdir(exist_ok=True)
    (fresh / '绿色.ktx').unlink(missing_ok=True)
    ui_actions = click(3, 'menu-atlas') + click(7, 'menu-atlas-ktx') + [
        {'frame': 10, 'op': 'atlas-choice', 'paths': [str(SOURCE / '绿色.png')]},
    ] + click(12, 'atlas-add-files') + [
        {'frame': 16, 'op': 'atlas-choice', 'paths': [str(fresh)]},
    ] + click(18, 'atlas-output-folder')
    selected = run(exe, 'ktx_ui_before_confirmation', ui_actions, frames=25)
    assert selected['atlas']['preview']['count'] == 1 and selected['atlas']['starts'] == 0
    assert not (fresh / '绿色.ktx').exists()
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
    restored = run(exe, 'restore_output_preference', click(3, 'menu-atlas') + click(7, 'menu-atlas-ktx'), frames=14, state=session)
    assert restored['atlas']['output'] == str(fresh)
    noise = SOURCE / '取消测试.png'
    Image.effect_noise((512, 512), 60).convert('RGBA').save(noise)
    cancel_dir = OUT / '取消输出'
    cancel_dir.mkdir(exist_ok=True)
    old_ktx = cancel_dir / '取消测试.ktx'
    old_ktx.write_bytes(b'previous KTX')
    cancelled = run(exe, 'cancel_encoder_keeps_old_output', [setup(2, cancel_dir, [noise], pack=False),
        {'frame': 4, 'op': 'atlas-start', 'overwrite': True}, {'frame': 6, 'op': 'wait', 'ms': 100},
        {'frame': 7, 'op': 'atlas-cancel'}, {'frame': 9, 'op': 'atlas-wait'}], frames=13)['atlas']
    assert cancelled['result'].get('cancelled') and cancelled['result']['remaining'] == 1, cancelled
    assert old_ktx.read_bytes() == b'previous KTX'
    noise.unlink()
    missing = run(exe,
        'missing_tool_config', [setup(2, output), {'frame': 4, 'op': 'atlas-start'}], frames=10,
        env={'PREFAB_PREVIEW_ATLAS_TOOLS': str(OUT / '不存在的Tools')})['atlas']
    assert missing['starts'] == 0 and not missing['preview']['ok']
    print('All atlas and KTX checks passed.', flush=True)


if __name__ == '__main__':
    main()
