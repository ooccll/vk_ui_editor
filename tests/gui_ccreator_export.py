"""Exercise the actual save/export menu, keyboard inputs and isolated publication paths."""
import argparse
import json
import os
from contextlib import contextmanager
from pathlib import Path

import gui_workspace_tabs as tabs
from gui_inspector_edit import text_edit

ROOT = Path(__file__).resolve().parents[1]
tabs.OUT = ROOT / 'tests/out/gui_ccreator_export'
PROJECT = ROOT / 'tests/out/ccreator_export/中文 工程/project'
PREFABS = PROJECT / 'assets/Prefab'
SOURCE = PREFABS / 'Working.prefab'
TARGET = PROJECT.parent / '客户端/Prefab/Working.prefab.ccreator'
JSON = PROJECT / 'json/Prefab/Working.prefab.json'
BASE = json.loads((PREFABS / '子目录/测试.prefab').read_text(encoding='utf-8'))


@contextmanager
def delayed_worker():
    # Exercise pending jobs deterministically, without changing the exporter.
    preload = tabs.OUT / 'delay-worker.cjs'
    preload.write_text('Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, 1500);', encoding='utf-8')
    previous = os.environ.get('NODE_OPTIONS')
    os.environ['NODE_OPTIONS'] = (previous or '') + ' --require "' + preload.as_posix() + '"'
    try:
        yield
    finally:
        if previous is None: os.environ.pop('NODE_OPTIONS', None)
        else: os.environ['NODE_OPTIONS'] = previous


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, default=ROOT / 'gui_imgui/build/vk_ui_editor_debug.exe')
    exe = parser.parse_args().exe
    tabs.OUT.mkdir(parents=True, exist_ok=True)
    os.environ['PREFAB_PREVIEW_NODE_CLIPBOARD_FILE'] = str(tabs.OUT / 'clipboard.json')
    os.environ['PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR'] = str(tabs.OUT / 'bridge')
    os.environ['LOCALAPPDATA'] = str(tabs.OUT / 'localappdata')
    result_record = Path(os.environ['LOCALAPPDATA']) / 'PrefabPreview/ccreator/last-gui-result.json'

    def run(name, actions=(), data=None, **kwargs):
        SOURCE.write_text(json.dumps(BASE if data is None else data, ensure_ascii=False), encoding='utf-8')
        for output in (JSON, TARGET):
            output.unlink(missing_ok=True)
        return tabs.run(exe, name, list(actions), root=PREFABS, source=SOURCE, reset=False, frames=kwargs.pop('frames', 48), **kwargs)

    def finish(frame=24):
        return [{'frame': frame, 'op': 'wait-ccreator'}]

    def successful(r):
        assert not r['dirty'] and not r['ccreator']['busy'] and r['ccreator']['result']['ok'], r['ccreator']
        assert TARGET.read_bytes()[4:8] == b'CCRE' and JSON.exists()
        assert Path(r['ccreator']['result']['binary_path']) == TARGET

    menu = tabs.click(3, 'menu-file') + tabs.click(8, 'menu-save-prefab') + finish()
    successful(run('menu_export', menu))
    successful(run('shortcut_export', tabs.key(5, 'ctrl+s') + finish()))
    successful(run('legacy_shortcut_alias', tabs.key(5, 'ctrl+alt+s') + finish()))
    edit = [{'frame': 3, 'op': 'set', 'id': 1, 'path': '/_name', 'value': 'PanelSaved'}]
    successful(run('inspector_save_generates', edit + tabs.click(8, 'save') + finish()))
    successful(run('tree_save_generates', edit + tabs.click(6, 'back') + tabs.click(12, 'save') + finish()))
    successful(run('docked_inspector_save_generates', edit + tabs.click(6, 'back') +
                   tabs.click(11, 'inspector-toggle') + tabs.click(16, 'save') + finish()))
    pure = run('internal_pure_save_unchanged', edit + [{'frame': 7, 'op': 'save'}])
    assert not pure['dirty'] and pure['ccreator']['starts'] == 0 and not TARGET.exists()
    with delayed_worker():
        busy = run('busy_save_does_not_repeat', tabs.key(3, 'ctrl+s') +
                   [{'frame': 6, 'op': 'set', 'id': 1, 'path': '/_name', 'value': 'StillUnsaved'}] +
                   tabs.key(8, 'ctrl+s') + tabs.click(11, 'save') +
                   tabs.click(15, 'menu-file') + tabs.click(19, 'menu-save-prefab') + finish(30))
        assert busy['ccreator']['starts'] == 1 and busy['dirty'] and not busy['saveErrorPopup']
        assert json.loads(SOURCE.read_text(encoding='utf-8'))[1]['_name'] != 'StillUnsaved'
    conflict_uuid = '30000000-0000-4000-8000-000000000001'
    conflict_files = [PROJECT / 'assets/Video' / name for name in ('GUI冲突甲.bk2', 'GUI冲突乙.bk2')]
    try:
        for p in conflict_files:
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(b'fixture')
            Path(str(p) + '.meta').write_text(json.dumps({'uuid': conflict_uuid, 'importer': 'asset'}), encoding='utf-8')
        unrelated = run('unrelated_conflict_logs_only', tabs.key(5, 'ctrl+s') + finish())
        successful(unrelated)
        warnings = unrelated['ccreator']['result']['warnings']
        assert any(conflict_uuid in w and all(str(p) in w for p in conflict_files) for w in warnings)
        assert not unrelated['saveErrorPopup']
        assert any(conflict_uuid in line for page in unrelated['workspaces'] for line in page['log'])

        # A directly referenced font shares its UUID with another source.
        font = PROJECT / 'assets/Fonts/字体.ttf'
        font_uuid = json.loads(Path(str(font) + '.meta').read_text(encoding='utf-8'))['uuid']
        Path(str(conflict_files[0]) + '.meta').write_text(json.dumps({'uuid': font_uuid, 'importer': 'asset'}), encoding='utf-8')
        related_data = json.loads(json.dumps(BASE)); related_data[1]['_components'] = [{'__id__': len(related_data)}]
        related_data.append({'__type__': 'cc.Label', 'node': {'__id__': 1}, '_N$string': '冲突字体',
                             '_isSystemFontUsed': False, '_N$file': {'__uuid__': font_uuid}})
        related = run('related_conflict_shows_failure', tabs.key(5, 'ctrl+s') + finish(), data=related_data)
        assert not related['dirty'] and related['saveErrorPopup'] and not related['ccreator']['result']['ok']
        assert all(s in related['saveError'] for s in ('资源 UUID 重复', font_uuid, str(font), str(conflict_files[0])))
        assert not TARGET.exists() and not JSON.exists()
    finally:
        for p in conflict_files:
            p.unlink(missing_ok=True)
            Path(str(p) + '.meta').unlink(missing_ok=True)
    ordinary = run('ordinary_save_generates', [{'frame': 3, 'op': 'set', 'id': 1, 'path': '/_name', 'value': 'SavedAndGenerated'}] + tabs.key(7, 'ctrl+s') + finish())
    successful(ordinary)
    assert json.loads(SOURCE.read_text(encoding='utf-8'))[1]['_name'] == 'SavedAndGenerated'
    draft = run('active_input_export', text_edit(3, '1:/_name', '输入后生成', enter=False) + tabs.key(13, 'ctrl+s') + finish())
    successful(draft)
    assert json.loads(SOURCE.read_text(encoding='utf-8'))[1]['_name'] == '输入后生成' and not draft['drafts']
    invalid = run('invalid_input_blocks_export', text_edit(3, '1:/_contentSize/width', '1.2.3', enter=False) + tabs.key(13, 'ctrl+s') + finish())
    assert invalid['drafts'] and invalid['ccreator']['starts'] == 0 and not TARGET.exists()
    held = run('held_shortcut_once', [{'frame': 4, 'op': 'key', 'key': 'ctrl+s', 'down': True},
        {'frame': 20, 'op': 'key', 'key': 'ctrl+s', 'down': False}] + finish())
    successful(held); assert held['ccreator']['starts'] == 1
    twice = run('regenerate_saved_prefab', tabs.key(4, 'ctrl+s') + finish(14) + tabs.key(20, 'ctrl+s') + finish(32))
    successful(twice); assert twice['ccreator']['starts'] == 2
    cross = run('switch_tab_keeps_owner', tabs.key(4, 'ctrl+s') + [{'frame': 7, 'op': 'new-tab'}] + finish())
    assert cross['ccreator']['result']['ok'] and Path(cross['ccreator']['result']['prefab']) == SOURCE
    assert not cross['current'] and TARGET.exists()
    closed = run('closed_tab_finishes_export', tabs.key(4, 'ctrl+s') + [{'frame': 7, 'op': 'close-tab'}] + finish())
    assert closed['ccreator']['result']['ok'] and TARGET.exists()
    missing = json.loads(json.dumps(BASE)); missing[1]['_components'] = [{'__id__': 3}]
    missing.append({'__type__': 'cc.Sprite', 'node': {'__id__': 1}, '_spriteFrame': {'__uuid__': 'missing-resource'}})
    failed = run('failure_keeps_saved_prefab', [{'frame': 3, 'op': 'set', 'id': 1, 'path': '/_name', 'value': 'SavedWithFailure'}] + tabs.key(7, 'ctrl+s') + finish(), data=missing)
    assert not failed['dirty'] and not failed['ccreator']['result']['ok'] and 'missing-resource' in failed['ccreator']['result']['error']
    assert failed['saveErrorPopup'] and 'ccreator 生成失败' in failed['saveError'] and 'missing-resource' in failed['saveError']
    assert json.loads(SOURCE.read_text(encoding='utf-8'))[1]['_name'] == 'SavedWithFailure' and not TARGET.exists()
    with delayed_worker():
        for data, ok in ((BASE, True), (missing, False)):
            suffix = 'success' if ok else 'failure'
            closed = run('confirm_save_close_' + suffix, edit + [{'frame': 6, 'op': 'close-tab'}] +
                         tabs.click(10, 'confirm-save') + finish(), data=data)
            assert not closed['current'] and closed['running'] and closed['ccreator']['starts'] == 1
            assert closed['ccreator']['result']['ok'] == ok
            assert TARGET.exists() == ok
            switched = run('confirm_save_switch_' + suffix, edit +
                           [{'frame': 6, 'op': 'open', 'path': str(PREFABS / '子目录/测试.prefab')}] +
                           tabs.click(10, 'confirm-save') + finish(), data=data)
            assert Path(switched['current']) == PREFABS / '子目录/测试.prefab'
            assert switched['ccreator']['result']['ok'] == ok and switched['ccreator']['starts'] == 1
            result_record.unlink(missing_ok=True)
            exited = run('confirm_save_exit_' + suffix, edit + [{'frame': 6, 'op': 'close'}] +
                         tabs.click(10, 'confirm-save'), data=data, frames=16)
            assert not exited['running'] and not exited['dirty'] and exited['ccreator']['starts'] == 1
            record = json.loads(result_record.read_text(encoding='utf-8'))
            assert Path(record['prefab']) == SOURCE and record['result']['ok'] == ok
            assert TARGET.exists() == ok
    invalid_close = run('invalid_input_blocks_close', text_edit(3, '1:/_contentSize/width', '1.2.3', enter=False) +
                        [{'frame': 13, 'op': 'close-tab'}] + tabs.click(17, 'confirm-save'))
    assert invalid_close['unsavedPopup'] and invalid_close['ccreator']['starts'] == 0
    assert Path(invalid_close['current']) == SOURCE
    newpath = PREFABS / '新建并生成.prefab'; newbinary = TARGET.parent / '新建并生成.prefab.ccreator'
    for p in (newpath, newbinary): p.unlink(missing_ok=True)
    new = run('new_prefab_first_export', tabs.key(3, 'ctrl+n') + [{'frame': 7, 'op': 'save-dialog', 'path': str(newpath)}] + tabs.key(10, 'ctrl+s') + finish())
    assert new['ccreator']['result']['ok'] and newbinary.exists() and Path(new['current']) == newpath
    canceled = run('new_prefab_cancel_export', tabs.key(3, 'ctrl+n') + [{'frame': 7, 'op': 'save-dialog', 'path': ''}] + tabs.key(10, 'ctrl+s') + finish())
    assert canceled['dirty'] and not canceled['current'] and canceled['ccreator']['starts'] == 0
    canceled_close = run('new_prefab_cancel_close_save', tabs.key(3, 'ctrl+n') +
                         [{'frame': 7, 'op': 'save-dialog', 'path': ''}, {'frame': 9, 'op': 'close-tab'}] +
                         tabs.click(13, 'confirm-save'))
    assert canceled_close['dirty'] and canceled_close['unsavedPopup'] and canceled_close['ccreator']['starts'] == 0
    old_node = os.environ.get('PREFAB_PREVIEW_NODE')
    try:
        os.environ['PREFAB_PREVIEW_NODE'] = str(tabs.OUT / 'missing-node.exe')
        no_node = run('missing_node_keeps_save', tabs.key(5, 'ctrl+s') + finish())
        assert not no_node['dirty'] and not no_node['ccreator']['result']['ok'] and not TARGET.exists()
    finally:
        if old_node is None: os.environ.pop('PREFAB_PREVIEW_NODE', None)
        else: os.environ['PREFAB_PREVIEW_NODE'] = old_node
    for scale in (1.5, 2): successful(run('menu_export_dpi_' + str(scale), menu, scale=scale))
    layout = run('menu_layout', tabs.click(5, 'menu-file'))
    controls = layout['controls']
    assert controls['menu-open-directory'][1] < controls['menu-save-prefab'][1]
    assert 'menu-save-ccreator' not in controls
    empty = run('empty_workspace_disabled', [{'frame': 3, 'op': 'new-tab'}] + tabs.key(7, 'ctrl+s') + tabs.click(13, 'menu-file'))
    assert not empty['current'] and empty['ccreator']['starts'] == 0
    print('All ccreator export GUI checks passed.')


if __name__ == '__main__':
    main()
