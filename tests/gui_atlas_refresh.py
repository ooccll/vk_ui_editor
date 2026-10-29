"""Atlas JSON publication and live resource invalidation in isolated Creator projects."""
import argparse
import copy
import json
import shutil
from pathlib import Path
import subprocess

from PIL import Image
from gui_atlas_tools import deny_replace, junction, REAL_TOOLS
from gui_inspector_edit import node, ref
from gui_workspace_tabs import click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'tests/out/gui_atlas_refresh'
SPRITE = '20000000-0000-4000-8000-000000000001'


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False), encoding='utf-8')


def index_fixture(project):
    tools = project / 'Tools/SpriteNameToFile'
    tools.mkdir(parents=True, exist_ok=True)
    (project / '游戏映射表').mkdir(exist_ok=True)
    shutil.copyfile(REAL_TOOLS / 'SpriteNameToFile/SpriteNameToFile.exe', tools / 'SpriteNameToFile.exe')
    (tools / 'SpriteNameToFile.ini').write_text('../../游戏映射表\n../../assets/UIAtlas\n../../assets/UIAtlas2\n', encoding='utf-8')


def fixture(name):
    project = OUT / name / '中文项目'
    prefabs = project / 'assets/Prefab'
    # Use a junction, just like the installed project. Its target is still inside this fixture.
    atlas = project / '游戏图集/子目录'
    atlas.mkdir(parents=True, exist_ok=True)
    prefabs.mkdir(parents=True, exist_ok=True)
    index_fixture(project)
    junction(project / 'assets/UIAtlas2', atlas.parent)
    png = atlas / '图集.PNG'
    Image.new('RGBA', (64, 32), (220, 20, 40, 255)).save(png)
    Image.new('RGBA', (64, 32), (20, 220, 40, 255)).save(project / '新版.png')
    sub = {'uuid': SPRITE, 'trimX': 0, 'trimY': 0, 'width': 64, 'height': 32,
           'offsetX': 0, 'offsetY': 0, 'rawWidth': 64, 'rawHeight': 32, 'rotated': False,
           'borderLeft': 0, 'borderRight': 0, 'borderTop': 0, 'borderBottom': 0,
           'texture_path': 'UIAtlas2\\子目录\\图集.png'}
    # The renderer uses a lowercase .png sibling, as in actual Creator atlases.
    png = png.with_suffix('.png')
    meta = {'uuid': '10000000-0000-4000-8000-000000000001', 'subMetas': {'帧.png': sub}}
    write(png.with_suffix('.plist.meta'), meta)
    sprite = {'__type__': 'cc.Sprite', 'node': ref(1), '_enabled': True,
              '_spriteFrame': {'__uuid__': SPRITE}, '_type': 0, '_sizeMode': 0, '_isTrimmedMode': True}
    document = [{'__type__': 'cc.Prefab', 'data': ref(1)}, node('Root', components=(2,)), sprite]
    for name in ['One', 'Two']:
        write(prefabs / (name + '.prefab'), document)
    return project, png, meta


def run(exe, name, project, actions, frames=40, scale=1):
    script, report = OUT / (name + '_script.json'), OUT / (name + '.json')
    # The atlas browser's refresh action now has a different meaning. Request
    # explicit Atlas JSON publication regardless of the browser's pack state.
    actions = [{**action, 'op': 'atlas-refresh-all'} if action['op'] == 'atlas-refresh' else action
               for action in actions]
    write(script, actions)
    command = [str(exe), '--prefab-root', str(project / 'assets/Prefab'), '--no-auto-index', '--no-state',
               '--open', str(project / 'assets/Prefab/One.prefab'), '--ui-scale', str(scale),
               '--shot', str(OUT / (name + '.png')), '--shot-frames', str(frames),
               '--edit-script', str(script), '--edit-report', str(report)]
    result = subprocess.run(command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
    assert result.returncode == 0, (name, result.stdout.decode('utf-8', errors='replace'))
    data = json.loads(report.read_text(encoding='utf-8'))
    assert not [e for e in data['events'] if e['error']], (name, data['events'])
    print('PASS', name, flush=True)
    return data


def checkpoints(data):
    return [e for e in data['events'] if e['op'] == 'tree-checkpoint']


def key(frame, name):
    return [{'frame': frame, 'op': 'key', 'key': name, 'down': True},
            {'frame': frame + 2, 'op': 'key', 'key': name, 'down': False}]


def atlas_checkpoints(data):
    return {e['label']: e['atlas'] for e in data['events'] if e['op'] == 'atlas-checkpoint'}


def manual_refresh_checks(exe):
    project, png, _ = fixture('手动开始')
    write(png.with_suffix('.json'), ['尚未刷新'])
    write(png.with_suffix('.json.meta'), {'uuid': '30000000-0000-4000-8000-000000000001'})
    index = project / '游戏映射表/UISpriteNameToFileTab.lua'
    index.write_text('-- 尚未刷新\n', encoding='utf-8')
    products = [png.with_suffix('.json'), png.with_suffix('.json.meta'), index]
    before = {p: (p.read_bytes(), p.stat().st_mtime_ns) for p in products}
    opened = click(3, 'menu-atlas') + click(7, 'menu-atlas-refresh')
    data = run(exe, 'manual_open_only', project, opened, frames=20)
    state = data['atlas']
    assert state['open'] and state['refreshing'] and state['starts'] == 0, state
    assert not state['busy'] and not state['result'] and not state['cancelRequested'], state
    assert state['stage'] == '等待开始刷新' and state['done'] == state['total'] == 0, state
    assert state['refreshActionLabel'] == '开始刷新' and state['refreshActionEnabled'], state
    assert 'atlas-refresh-action' in data['controls'] and 'atlas-close' not in data['controls']
    assert all((p.read_bytes(), p.stat().st_mtime_ns) == value for p, value in before.items())
    data = run(exe, 'manual_escape_before_start', project, opened + key(12, 'escape'), frames=18)
    assert not data['atlas']['open'] and data['atlas']['starts'] == 0
    assert all((p.read_bytes(), p.stat().st_mtime_ns) == value for p, value in before.items())

    actions = opened + [{'frame': 10, 'op': 'atlas-refresh-hold'}] + click(12, 'atlas-refresh-action') + [
        {'frame': 16, 'op': 'atlas-checkpoint', 'label': 'running'},
    ] + key(18, 'enter') + [
        {'frame': 22, 'op': 'atlas-refresh'}, {'frame': 22, 'op': 'atlas-refresh'},
        {'frame': 24, 'op': 'atlas-checkpoint', 'label': 'still_running'},
    ] + click(26, 'atlas-refresh-action') + [
        {'frame': 30, 'op': 'atlas-wait'},
        {'frame': 32, 'op': 'atlas-checkpoint', 'label': 'cancelled'},
        {'frame': 34, 'op': 'atlas-refresh-hold', 'hold': False},
    ] + click(38, 'atlas-refresh-action') + [
        {'frame': 41, 'op': 'atlas-wait'},
        {'frame': 43, 'op': 'atlas-checkpoint', 'label': 'completed'},
        {'frame': 45, 'op': 'atlas-refresh-hold'},
    ] + click(49, 'atlas-refresh-action') + [
        {'frame': 52, 'op': 'atlas-checkpoint', 'label': 'restarted'},
    ] + key(54, 'escape') + [
        {'frame': 58, 'op': 'atlas-wait'},
        {'frame': 60, 'op': 'atlas-checkpoint', 'label': 'escape_cancelled'},
        {'frame': 62, 'op': 'atlas-refresh-hold', 'hold': False},
    ] + key(64, 'escape')
    data = run(exe, 'manual_start_cancel_restart', project, actions, frames=70)
    states = atlas_checkpoints(data)
    for label in ('running', 'still_running', 'restarted'):
        state = states[label]
        assert state['refreshRunning'] and state['refreshActionLabel'] == '取消刷新', state
        assert not state['result'] and not state['cancelRequested'], state
    assert states['running']['starts'] == states['still_running']['starts'] == 1
    assert states['restarted']['starts'] == 3
    for label in ('cancelled', 'completed', 'escape_cancelled'):
        state = states[label]
        assert state['open'] and not state['busy'] and not state['refreshRunning'], state
        assert state['refreshActionLabel'] == '开始刷新' and state['refreshActionEnabled'], state
    assert states['cancelled']['result']['cancelled'] and states['cancelled']['cancelRequested']
    assert states['cancelled']['result']['outputs'] == []
    assert states['completed']['starts'] == 2 and states['completed']['result']['ok']
    assert states['completed']['result']['index_status'] == 'succeeded'
    assert states['escape_cancelled']['result']['cancelled'] and states['escape_cancelled']['cancelRequested']
    assert not data['atlas']['open'] and data['atlas']['starts'] == 3

    project, png, meta = fixture('失败后重试')
    png.with_suffix('.plist.meta').write_text('{', encoding='utf-8')
    data = run(exe, 'manual_retry_failure', project, opened + click(12, 'atlas-refresh-action') + [
        {'frame': 16, 'op': 'atlas-wait'},
        {'frame': 18, 'op': 'atlas-checkpoint', 'label': 'failed'},
        {'frame': 21, 'op': 'external-write', 'path': str(png.with_suffix('.plist.meta')), 'document': meta},
    ] + key(26, 'enter') + [
        {'frame': 30, 'op': 'atlas-wait'},
    ], frames=34)
    failed = atlas_checkpoints(data)['failed']
    assert failed['result']['failed'] == 1 and not failed['result']['ok'], failed
    assert failed['refreshActionLabel'] == '开始刷新' and failed['refreshActionEnabled'], failed
    assert data['atlas']['starts'] == 2 and data['atlas']['result']['ok'], data['atlas']

    project, _, _ = fixture('其他任务占用')
    data = run(exe, 'manual_external_busy', project, opened + [
        {'frame': 10, 'op': 'atlas-external-busy'},
    ] + click(14, 'atlas-refresh-action') + key(18, 'enter') + [
        {'frame': 22, 'op': 'atlas-refresh'},
        {'frame': 23, 'op': 'atlas-checkpoint', 'label': 'blocked'},
    ] + key(24, 'escape') + [
        {'frame': 28, 'op': 'atlas-checkpoint', 'label': 'closed'},
        {'frame': 30, 'op': 'atlas-external-busy', 'busy': False},
    ] + click(34, 'menu-atlas') + click(38, 'menu-atlas-refresh'), frames=44)
    states = atlas_checkpoints(data)
    blocked = states['blocked']
    assert blocked['busy'] and not blocked['refreshRunning'] and blocked['starts'] == 0, blocked
    assert blocked['refreshActionLabel'] == '开始刷新' and not blocked['refreshActionEnabled'], blocked
    assert not blocked['cancelRequested'] and not states['closed']['open'] and states['closed']['busy']
    assert data['atlas']['open'] and data['atlas']['starts'] == 0 and data['atlas']['refreshActionEnabled']


def layout_checks(exe):
    project, _, _ = fixture('稳定布局')
    long_path = '刷新：G:/中文项目/' + '很长的图集目录/' * 24 + '图片.png'
    states = [
        {'stage': '等待开始刷新', 'running': False},
        {'stage': '扫描 Atlas'},
        {'stage': '刷新：短.png', 'done': 1, 'total': 10},
        {'stage': long_path, 'done': 8, 'total': 10},
        {'stage': 'Atlas 刷新结束', 'done': 10, 'total': 10, 'running': False,
         'result': {'ok': True, 'completed': 10, 'failed': 0, 'remaining': 0}},
        {'stage': 'Atlas 刷新结束（部分失败）', 'done': 10, 'total': 10, 'running': False,
         'result': {'ok': False, 'completed': 8, 'failed': 2, 'remaining': 0,
                    'errors': [long_path + '：文件损坏'] * 20}},
        {'stage': '刷新：取消时的路径.png', 'done': 5, 'total': 10, 'running': False,
         'result': {'ok': False, 'cancelled': True, 'completed': 5, 'remaining': 5, 'error': '任务已取消'}},
    ]
    for scale in [1, 1.5, 2]:
        for size in [None, (640, 480), (320, 240)]:
            name = 'stable_layout_' + str(scale) + ('_default' if size is None else '_' + str(size[0]))
            actions = [] if size is None else [{'frame': 1, 'op': 'viewport-size', 'width': size[0], 'height': size[1]}]
            actions += [{'frame': 4 + i * 4, 'op': 'atlas-layout-state', **state} for i, state in enumerate(states)]
            actions += [{'frame': 17, 'op': 'hover', 'target': 'atlas-refresh-path'}]
            actions += [{'frame': 18, 'op': 'wait', 'ms': 350},
                        {'frame': 19, 'op': 'wait', 'ms': 50},
                        {'frame': 21, 'op': 'hover', 'target': 'atlas-refresh-action'}]
            actions.sort(key=lambda a: a['frame'])
            data = run(exe, name, project, actions, frames=33, scale=scale)
            samples = data['atlas']['layoutSamples']
            assert {s['stage'] for s in samples} == {s['stage'] for s in states}
            for control in ['window', 'atlas-refresh-path', 'atlas-progress', 'atlas-refresh-action']:
                bounds = [s[control] for s in samples]
                assert all(b == bounds[0] for b in bounds), (name, control, bounds)
            assert any('atlas-refresh-path-tooltip' in sample for sample in samples)
            image_width, image_height = Image.open(OUT / (name + '.png')).size
            for sample in samples:
                x0, y0, x1, y1 = sample['window']
                assert 0 <= x0 < x1 <= image_width and 0 <= y0 < y1 <= image_height, (name, sample)
                for control in ['atlas-refresh-path', 'atlas-progress', 'atlas-refresh-action']:
                    a, b, c, d = sample[control]
                    assert x0 <= a < c <= x1 and y0 <= b < d <= y1, (name, control, sample)
                assert sample['atlas-progress'][3] <= sample['atlas-refresh-action'][1], (name, sample)
                assert abs(sample['atlas-refresh-action'][2] - sample['atlas-refresh-path'][2]) < 1, (name, sample)
                assert sample['actionLabel'] == ('取消刷新' if sample['running'] else '开始刷新'), sample


def escape_checks(exe):
    project, _, _ = fixture('ESC关闭')
    for running in (True, False):
        actions = [{'frame': 4, 'op': 'atlas-layout-state', 'running': running,
                    'stage': '刷新进度', 'done': 5, 'total': 10},
                   {'frame': 8, 'op': 'key', 'key': 'escape', 'down': True},
                   {'frame': 10, 'op': 'key', 'key': 'escape', 'down': False}]
        data = run(exe, 'escape_running' if running else 'escape_finished', project, actions, frames=14)
        # Running Escape requests cancellation; the result remains available.
        assert data['atlas']['open'] == running, data['atlas']
        assert ('atlas-refresh-action' in data['controls']) == running
    data = run(exe, 'escape_real_refresh_finished', project,
               [{'frame': 2, 'op': 'atlas-refresh'}, {'frame': 4, 'op': 'atlas-wait'},
                {'frame': 8, 'op': 'key', 'key': 'escape', 'down': True},
                {'frame': 10, 'op': 'key', 'key': 'escape', 'down': False}], frames=14)
    assert not data['atlas']['open'] and 'atlas-refresh-action' not in data['controls']
    assert data['atlas']['result']['ok'], data['atlas']


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, default=ROOT / 'gui_imgui/build/vk_ui_editor_debug.exe')
    exe = parser.parse_args().exe.resolve()
    project, png, meta = fixture('发布')
    legacy = project / 'assets/UIAtlas/旧图集.png'
    legacy.parent.mkdir(exist_ok=True)
    Image.new('RGBA', (64, 32)).save(legacy)
    bordered = copy.deepcopy(meta)
    bordered['subMetas']['帧.png'].update(borderRight=7, offsetX=-3, rotated=True)
    write(legacy.with_suffix('.plist.meta'), bordered)
    write(png.with_suffix('.json'), ['old'])
    for kind in ['缺失', '损坏']:
        bad = png.parent / (kind + '.png')
        Image.new('RGBA', (1, 1)).save(bad)
        write(bad.with_suffix('.json'), [{'name': kind}])
        if kind == '损坏':
            bad.with_suffix('.plist.meta').write_text('{', encoding='utf-8')
    untouched = {p: p.read_bytes() for p in [png, png.with_suffix('.plist.meta'), legacy.with_suffix('.plist.meta')]}
    data = run(exe, 'menu_refresh', project, click(3, 'menu-atlas') + click(7, 'menu-atlas-refresh') +
               click(11, 'atlas-refresh-action') + [{'frame': 14, 'op': 'atlas-wait'}], frames=20)
    assert data['atlas']['result']['completed'] == 2 and data['atlas']['result']['failed'] == 2
    assert not data['atlas']['result']['ok']
    for path, before in untouched.items():
        assert path.read_bytes() == before
    for kind in ['缺失', '损坏']:
        assert json.loads((png.parent / (kind + '.json')).read_text(encoding='utf-8')) == [{'name': kind}]
    assert data['atlas']['result']['index_status'] == 'succeeded'
    frame = json.loads(png.with_suffix('.json').read_text(encoding='utf-8'))[0]
    assert frame == {'name': '帧.png', 'texturePath': 'UIAtlas2/子目录/图集.png',
                     'rect': {'x': 0, 'y': 0, 'w': 64, 'h': 32}, 'offset': {'x': 0, 'y': 0},
                     'rotated': False, 'originalSize': {'w': 64, 'h': 32},
                     'centerRect': {'x': 0, 'y': 0, 'w': 64, 'h': 32}}
    frame = json.loads(legacy.with_suffix('.json').read_text(encoding='utf-8'))[0]
    # Cocos checks the misspelled borderRgith key. A missing key becomes undefined,
    # and undefined != 0 is true in JavaScript, so centerRect is always emitted.
    assert frame['centerRect'] == {'x': 0, 'y': 0, 'w': 57, 'h': 32}
    assert frame['rotated'] and frame['offset']['x'] == -3
    refreshed = png.with_suffix('.json').read_bytes()
    assert not refreshed.endswith(b'\n')
    assert b'"x": 0.0' not in refreshed and b'"w": 57.0' not in refreshed
    bordered['subMetas']['帧.png']['borderBottom'] = 0.5
    write(legacy.with_suffix('.plist.meta'), bordered)
    run(exe, 'decimal_center_rect', project, [{'frame': 2, 'op': 'atlas-refresh'}, {'frame': 4, 'op': 'atlas-wait'}])
    frame = json.loads(legacy.with_suffix('.json').read_text(encoding='utf-8'))[0]
    assert frame['centerRect'] == {'x': 0, 'y': 0, 'w': 57, 'h': 31.5}
    write(png.with_suffix('.json'), [{'name': 'locked'}])
    with deny_replace(png.with_suffix('.json')):
        data = run(exe, 'locked_json', project, [{'frame': 2, 'op': 'atlas-refresh'}, {'frame': 4, 'op': 'atlas-wait'}])
    assert data['atlas']['result']['failed'] == 3 and data['atlas']['result']['completed'] == 1
    assert json.loads(png.with_suffix('.json').read_text(encoding='utf-8')) == [{'name': 'locked'}]
    assert not list(png.parent.glob('.prefab-atlas-*.tmp'))
    data = run(exe, 'refresh_then_pack_dialog', project, [
        {'frame': 2, 'op': 'atlas-refresh'}, {'frame': 3, 'op': 'atlas-wait'}] +
        key(6, 'escape') + click(10, 'menu-atlas') + click(14, 'menu-atlas-pack'), frames=20)
    assert data['atlas']['open'] and not data['atlas']['refreshing'] and not data['atlas']['result']

    for scale in [1, 1.5, 2]:
        project, png, meta = fixture('预览' + str(scale))
        actions = [{'frame': 2, 'op': 'tree-checkpoint'},
                   {'frame': 3, 'op': 'new-tab', 'path': str(project / 'assets/Prefab/Two.prefab')},
                   {'frame': 6, 'op': 'set', 'id': 1, 'path': '/_name', 'value': '未保存'},
                   {'frame': 8, 'op': 'tree-checkpoint'},
                   {'frame': 9, 'op': 'external-copy', 'source': str(project / '新版.png'), 'path': str(png)},
                   {'frame': 10, 'op': 'tree-checkpoint'},
                   {'frame': 11, 'op': 'atlas-refresh'}, {'frame': 11, 'op': 'atlas-refresh'},
                   {'frame': 12, 'op': 'atlas-wait'}] + key(15, 'escape') + [
                   {'frame': 18, 'op': 'tree-checkpoint'}, {'frame': 19, 'op': 'activate-tab', 'tab': 1},
                   {'frame': 22, 'op': 'tree-checkpoint'}, {'frame': 23, 'op': 'activate-tab', 'tab': 2}]
        data = run(exe, 'live_preview_' + str(scale), project, actions, scale=scale)
        old, dirty, stale, fresh, other = checkpoints(data)
        assert old['imageHash'] == dirty['imageHash']
        # Auto-refresh can already publish the replacement before the menu click.
        assert stale['imageHash'] in (old['imageHash'], fresh['imageHash'])
        assert fresh['imageHash'] != old['imageHash'] and fresh['imageHash'] == other['imageHash']
        assert dirty['document'] == fresh['document'] and fresh['dirty'] and data['canUndo']
        assert data['atlas']['starts'] == 1 and data['atlas']['result']['ok']
        assert json.loads((project / 'assets/Prefab/Two.prefab').read_text(encoding='utf-8'))[1]['_name'] == 'Root'

    project, png, meta = fixture('元数据')
    pixels = Image.new('RGBA', (64, 32), (220, 20, 40, 255))
    pixels.paste((20, 220, 40, 255), (32, 0, 64, 32))
    pixels.save(png)
    meta['subMetas']['帧.png'].update(width=32, rawWidth=32)
    write(png.with_suffix('.plist.meta'), meta)
    changed = copy.deepcopy(meta)
    changed['subMetas']['帧.png'].update(trimX=32)
    data = run(exe, 'metadata_reload', project, [
        {'frame': 2, 'op': 'tree-checkpoint'},
        {'frame': 3, 'op': 'external-write', 'path': str(png.with_suffix('.plist.meta')), 'document': changed},
        {'frame': 4, 'op': 'atlas-refresh'}, {'frame': 5, 'op': 'atlas-wait'},
        {'frame': 8, 'op': 'tree-checkpoint'}])
    assert checkpoints(data)[0]['imageHash'] != checkpoints(data)[1]['imageHash']
    assert json.loads(png.with_suffix('.json').read_text(encoding='utf-8'))[0]['rect']['x'] == 32

    project, _, _ = fixture('空目录')
    # A separate empty project remains within the fixture; no deletion through junctions.
    empty = project / '空工程'
    write(empty / 'assets/Prefab/One.prefab', [{'__type__': 'cc.Prefab', 'data': ref(1)}, node('Root')])
    index_fixture(empty)
    data = run(exe, 'empty_refresh', empty, [{'frame': 2, 'op': 'atlas-refresh'}, {'frame': 3, 'op': 'atlas-wait'}])
    assert data['atlas']['result']['ok'] and data['atlas']['result']['completed'] == 0
    assert data['atlas']['result']['index_status'] == 'succeeded'
    assert any('资源预览已请求更新' in line for page in data['workspaces'] for line in page['log'])
    # Exercise the production AI host, without starting an external model.
    project, png, _ = fixture('AI刷新')
    run(exe, 'ai_baseline', project, [{'frame': 2, 'op': 'atlas-refresh'}, {'frame': 4, 'op': 'atlas-wait'}])
    index = project / '游戏映射表/UISpriteNameToFileTab.lua'
    expected = {p: p.read_bytes() for p in (png.with_suffix('.json'), png.with_suffix('.json.meta'), index)}
    data = run(exe, 'ai_refresh', project, [
        {'frame': 2, 'op': 'ai-prompt', 'text': '刷新全部 Atlas，更新游戏 JSON 和映射表'},
        {'frame': 3, 'op': 'ai-test-begin'},
        {'frame': 5, 'op': 'ai-test-call', 'tool': 'prefab_execute_command', 'recordAs': 'refresh',
         'args': {'command': 'atlas.refresh', 'parameters': {}}},
        {'frame': 7, 'op': 'ai-test-call', 'tool': 'prefab_wait_job', 'jobFrom': 'refresh',
         'waitForJob': True, 'timeoutMs': 30000, 'args': {}},
        {'frame': 10, 'op': 'ai-test-end'}], frames=14)
    completed = [e['result'] for e in data['events'] if e['op'] == 'ai-test-call'][-1]
    assert completed['ok'] and completed['result']['index_status'] == 'succeeded', completed
    assert all(p.read_bytes() == content for p, content in expected.items())
    manual_refresh_checks(exe)
    layout_checks(exe)
    escape_checks(exe)
    print('All Atlas refresh scenarios passed.', flush=True)


if __name__ == '__main__':
    main()
