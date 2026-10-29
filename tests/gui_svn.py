"""Exercise SVN menus and save/export sequencing with real GUI input and a temporary repository."""
import argparse
import json
import os
from pathlib import Path
import shutil
import tempfile

import gui_workspace_tabs as tabs
from gui_inspector_edit import node, ref, text_edit
from svn_commit_test import command, write, SVN, ADMIN

ROOT = Path(__file__).resolve().parents[1]
tabs.OUT = ROOT / 'tests/out/gui_svn'


def fixture(name):
    n = node(name)
    n['_prefab'] = ref(2)
    return [{'__type__': 'cc.Prefab', 'data': ref(1)}, n,
            {'__type__': 'cc.PrefabInfo', 'root': ref(1), 'asset': ref(0), 'fileId': 'stable'}]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, default=ROOT / 'gui_imgui/build/vk_ui_editor_debug.exe')
    exe = parser.parse_args().exe
    exporter = Path(os.environ.get('PREFAB_PREVIEW_CCREATOR_TEST_EXPORTER',
                                  r'G:\HD\sword3-products\tools\CocosCreator\project\packages\creator-luacpp-support'))
    with tempfile.TemporaryDirectory(prefix='gui_svn_') as tmp:
        tmp = Path(tmp)
        repo, wc = tmp / 'repo', tmp / 'wc'
        command(ADMIN, 'create', repo)
        command(SVN, 'checkout', repo.as_uri(), wc)
        project = wc / 'tools/CocosCreator/project'
        prefabs = project / 'assets/Prefab'
        mui = wc / 'client/mui'
        engine = wc / 'tools/CocosCreator/engine'
        scheme = wc / 'client/ui/Scheme'
        common = wc / 'client/ui/Script/common'
        for directory in (mui, engine, scheme, common):
            directory.mkdir(parents=True, exist_ok=True)
        plugin = project / 'packages/creator-luacpp-support'
        shutil.copytree(exporter / 'core/parser', plugin / 'core/parser')
        for name in ('CreatorReader.fbs', 'bin/flatc.exe'):
            (plugin / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(exporter / name, plugin / name)
        write(project / 'settings/creator-luacpp-support.json',
              {'path': os.sep + os.path.relpath(mui, plugin / 'core'), 'autoBuild': True})
        write(project / 'settings/project.json', {'collision-matrix': [[True]]})
        a = write(prefabs / '甲/Same.prefab', fixture('甲'))
        b = write(prefabs / '乙/Same.prefab', fixture('乙'))
        command(SVN, 'add', prefabs, project / 'settings', mui, engine, scheme, common, '--parents')
        command(SVN, 'commit', wc, '-m', 'isolated GUI baseline')

        def run(name, actions=(), **kwargs):
            write(a, fixture('甲')); write(b, fixture('乙'))
            return tabs.run(exe, name, [{'frame': 1, 'op': 'svn-no-launch'}] + list(actions),
                            root=prefabs, source=a, reset=False, frames=kwargs.pop('frames', 45), **kwargs)

        def submit(frame=12, all=False):
            return tabs.click(frame, 'menu-svn') + tabs.click(frame + 5, 'menu-svn-all' if all else 'menu-svn-current') + [
                {'frame': frame + 10, 'op': 'wait-svn'}]

        menu = run('menu_labels', tabs.click(6, 'menu-svn'))
        assert {'menu-svn-update', 'menu-svn-commit', 'menu-svn-current', 'menu-svn-all'} <= set(menu['controls'])
        assert menu['controls']['menu-export'][0] < menu['controls']['menu-svn'][0] < menu['controls']['menu-run'][0]
        assert menu['controls']['menu-svn-update'][3] <= menu['controls']['menu-svn-commit'][1]
        assert menu['controls']['menu-svn-commit'][3] <= menu['controls']['menu-svn-current'][1]
        update = run('update_targets', tabs.click(6, 'menu-svn') + tabs.click(11, 'menu-svn-update'))
        expected_update = [project, engine, mui, scheme, common]
        assert update['svn']['updateRequests'] == 1, update['svn']
        assert [Path(p) for p in update['svn']['updatePaths']] == expected_update, update['svn']
        assert not update['svn']['active'] and update['ccreator']['starts'] == 0, update
        assert '已打开 TortoiseSVN 更新窗口' in update['status'], update['status']
        expected_commit = [project / name for name in ('assets', 'UIAtlas', 'UIAtlas2', 'packages', 'Tools')] + [
            engine / 'cocos2d', engine / 'editor', engine / 'modules.json', mui, common, scheme]
        commit = run('commit_keeps_unsaved_prefab', [
            {'frame': 3, 'op': 'set', 'id': 1, 'path': '/_name', 'value': '尚未保存'}] +
            tabs.click(6, 'menu-svn') + tabs.click(11, 'menu-svn-commit'))
        assert commit['svn']['commitRequests'] == 1 and commit['svn']['updateRequests'] == 0, commit['svn']
        assert [Path(p) for p in commit['svn']['commitPaths']] == expected_commit, commit['svn']
        assert commit['dirty'] and commit['ccreator']['starts'] == 0 and not commit['svn']['active'], commit
        assert commit['document'][1]['_name'] == '尚未保存', commit['document']
        assert json.loads(a.read_text(encoding='utf-8'))[1]['_name'] == '甲'
        assert not (mui / 'Prefab/甲/Same.prefab.ccreator').exists()
        assert '已打开 TortoiseSVN 提交窗口' in commit['status'], commit['status']
        assert commit['svn']['groupCount'] == 0 and commit['svn']['launchRequests'] == 0, commit['svn']
        blank_commit = run('commit_without_open_prefab', [{'frame': 3, 'op': 'new-tab'}] +
                           tabs.click(6, 'menu-svn') + tabs.click(11, 'menu-svn-commit'))
        assert blank_commit['svn']['commitRequests'] == 1 and blank_commit['ccreator']['starts'] == 0, blank_commit
        assert [Path(p) for p in blank_commit['svn']['commitPaths']] == expected_commit, blank_commit['svn']
        assert not blank_commit['current']
        bad_root = tmp / 'unrelated/assets/Prefab'
        bad_prefab = write(bad_root / 'Test.prefab', fixture('无法定位'))
        invalid_root = tabs.run(exe, 'commit_invalid_root', [
            {'frame': 1, 'op': 'svn-no-launch'}] + tabs.click(6, 'menu-svn') + tabs.click(11, 'menu-svn-commit'),
            root=bad_root, source=bad_prefab, reset=False, frames=30)
        assert invalid_root['svn']['commitRequests'] == 0 and '无法定位游戏工程根目录' in invalid_root['status'], invalid_root
        assert any('[错误] SVN 提交失败' in line for line in invalid_root['log']), invalid_root['log']
        current = run('current_saves_and_generates', [
            {'frame': 3, 'op': 'set', 'id': 1, 'path': '/_name', 'value': '提交前保存'}] + submit())
        assert current['svn']['ok'] and current['svn']['prefabCount'] == 1 and current['svn']['groupCount'] == 1, current['svn']
        assert not current['dirty'] and current['ccreator']['starts'] == 1
        assert json.loads(a.read_text(encoding='utf-8'))[1]['_name'] == '提交前保存'
        assert (mui / 'Prefab/甲/Same.prefab.ccreator').read_bytes()[4:8] == b'CCRE'
        draft = run('active_draft_saved', text_edit(3, '1:/_name', '草稿已保存', enter=False) + submit(15))
        assert draft['svn']['ok'] and not draft['drafts'], draft['svn']
        assert json.loads(a.read_text(encoding='utf-8'))[1]['_name'] == '草稿已保存'

        state = tmp / 'session.json'
        pages = [{'id': i, 'prefab_root': str(prefabs), 'current': str(p) if p else ''}
                 for i, p in enumerate([a, b, a, None], 1)]
        write(state, {'version': 2, 'active_workspace': 1, 'workspaces': pages})
        all_pages = run('all_restored_pages_deduplicated', submit(8, all=True), state=state, restore=True)
        assert all_pages['svn']['ok'] and all_pages['svn']['prefabCount'] == 2, all_pages['svn']
        assert all_pages['ccreator']['starts'] == 2
        assert (mui / 'Prefab/乙/Same.prefab.ccreator').read_bytes()[4:8] == b'CCRE'
        assert len(all_pages['workspaces']) == 4

        empty = run('blank_current_disabled', [{'frame': 3, 'op': 'new-tab'}] + submit())
        assert empty['ccreator']['starts'] == 0 and not empty['svn']['active']
        canceled = run('untitled_cancel_stops', [{'frame': 3, 'op': 'new-prefab'},
            {'frame': 6, 'op': 'save-dialog', 'path': ''}] + submit())
        assert not canceled['svn']['ok'] and '取消' in canceled['svn']['message'] and canceled['ccreator']['starts'] == 0
        new_path = prefabs / '新预制.prefab'
        new = run('untitled_save_then_generate', [{'frame': 3, 'op': 'new-prefab'},
            {'frame': 6, 'op': 'save-dialog', 'path': str(new_path)}] + submit())
        assert new['svn']['ok'] and new['svn']['prefabCount'] == 1, new['svn']
        assert (mui / 'Prefab/新预制.prefab.ccreator').exists()
        invalid = run('invalid_draft_stops', text_edit(3, '1:/_contentSize/width', '1.2.3', enter=False) + submit(15))
        assert not invalid['svn']['ok'] and invalid['ccreator']['starts'] == 0 and invalid['svn']['groupCount'] == 0
        old = os.environ.get('PREFAB_PREVIEW_NODE')
        try:
            os.environ['PREFAB_PREVIEW_NODE'] = str(tmp / 'missing-node.exe')
            failed = run('generation_failure_stops', submit())
            assert not failed['svn']['ok'] and failed['svn']['groupCount'] == 0 and '生成失败' in failed['svn']['message'], failed['svn']
        finally:
            if old is None:
                os.environ.pop('PREFAB_PREVIEW_NODE', None)
            else:
                os.environ['PREFAB_PREVIEW_NODE'] = old
        expected_tip = '与 CocosCreator 的 Commit 功能一致，提交以下目录及文件：\n' + '\n'.join(
            '/' + p.relative_to(wc).as_posix() for p in expected_commit)
        for scale in (1, 1.5, 2):
            r = run('menu_dpi_' + str(scale), tabs.click(6, 'menu-svn'), scale=scale)
            assert r['controls']['menu-svn-update'][3] <= r['controls']['menu-svn-commit'][1]
            assert r['controls']['menu-svn-commit'][3] <= r['controls']['menu-svn-current'][1]
            assert r['controls']['menu-svn-current'][3] <= r['controls']['menu-svn-all'][1]
            tip = run('commit_tooltip_' + str(scale), tabs.click(5, 'menu-svn') + [
                {'frame': 10, 'op': 'hover', 'target': 'menu-svn-commit'}], scale=scale)
            assert tip['svn']['commitTooltip'] == expected_tip, tip['svn']
            assert 'menu-svn-commit-tooltip' in tip['controls'], tip['controls']
            assert tip['svn']['directoryActionsEnabled']
        busy = run('commit_disabled_during_ai', [
            {'frame': 2, 'op': 'ai-config', 'visible': False}, {'frame': 3, 'op': 'ai-test-begin'}] +
            tabs.click(6, 'menu-svn') + tabs.click(11, 'menu-svn-commit') + [
            {'frame': 17, 'op': 'svn-commit'}])
        assert not busy['svn']['directoryActionsEnabled'] and busy['svn']['commitRequests'] == 0, busy['svn']
        assert busy['svn']['commitTooltip'] == expected_tip and 'menu-svn-commit-tooltip' in busy['controls'], busy
        tooltip = run('menu_tooltip', tabs.click(5, 'menu-svn') + [{'frame': 10, 'op': 'hover', 'target': 'menu-svn-current'}])
        update_tooltip = run('update_tooltip', tabs.click(5, 'menu-svn') + [{'frame': 10, 'op': 'hover', 'target': 'menu-svn-update'}])
        # Vary the content during the same open popup, then transition to its stopped result.
        for scale in (1, 1.5, 2):
            actions = [
                {'frame': 2, 'op': 'svn-pause', 'stage': 'prepare'},
                {'frame': 3, 'op': 'svn-submit'},
                {'frame': 5, 'op': 'svn-progress-text', 'text': '查询 SVN 状态：短路径'},
                {'frame': 8, 'op': 'svn-layout'},
                {'frame': 10, 'op': 'svn-progress-text', 'text': '查询 SVN 状态：C:/' + '很长的中文路径/' * 70},
                {'frame': 14, 'op': 'svn-layout'},
                {'frame': 16, 'op': 'svn-progress-text', 'text': ('查询多个文件\n' * 30)},
                {'frame': 20, 'op': 'svn-layout'},
                # Enter must not activate the only Stop button while running.
                {'frame': 21, 'op': 'key', 'key': 'enter', 'down': True},
                {'frame': 22, 'op': 'key', 'key': 'enter', 'down': False},
            ] + tabs.click(24, 'svn-stop') + [
                {'frame': 28, 'op': 'wait-svn'}, {'frame': 30, 'op': 'svn-layout'},
                {'frame': 32, 'op': 'svn-progress-text', 'result': True, 'text': '多行结果详情\n' * 30},
                {'frame': 35, 'op': 'svn-layout'},
            ]
            r = run('fixed_dialog_' + str(scale), actions, scale=scale, frames=39)
            assert r['svn']['cancelled'] and not r['svn']['active'] and r['svn']['launchRequests'] == 0
            snapshots = [e for e in r['events'] if e['op'] == 'svn-layout']
            assert len(snapshots) == 5
            rect = snapshots[0]['svn-dialog']
            assert abs(rect[2] - rect[0] - 420 * scale) <= 1 and abs(rect[3] - rect[1] - 160 * scale) <= 1, rect
            button = snapshots[0]['svn-stop']
            assert button[0] > (rect[0] + rect[2]) / 2 and button[3] <= rect[3]
            for s in snapshots:
                assert s['svn-dialog'] == rect, snapshots
                assert s.get('svn-stop', s.get('svn-close')) == button, snapshots
            assert not any('[错误] 已停止' in line for page in r['workspaces'] for line in page['log'])

        for stage in ('generating', 'result'):
            stopped = run('stop_' + stage, [
                {'frame': 2, 'op': 'svn-pause', 'stage': stage}, {'frame': 3, 'op': 'svn-submit'},
                {'frame': 8, 'op': 'wait-svn-stage', 'stage': stage},
            ] + tabs.click(12, 'svn-stop') + [
                {'frame': 13, 'op': 'svn-pause', 'stage': ''}, {'frame': 18, 'op': 'wait-svn'}])
            assert stopped['svn']['cancelled'] and not stopped['svn']['active'] and stopped['svn']['launchRequests'] == 0, stopped['svn']
            assert stopped['ccreator']['result']['ok'] and not stopped['ccreator']['busy'], stopped['ccreator']
        restarted = run('stop_then_retry', [
            {'frame': 2, 'op': 'svn-pause', 'stage': 'prepare'}, {'frame': 3, 'op': 'svn-submit'},
        ] + tabs.click(7, 'svn-stop') + tabs.click(12, 'svn-close') + [
            {'frame': 16, 'op': 'svn-pause', 'stage': ''}, {'frame': 17, 'op': 'svn-submit'},
            {'frame': 23, 'op': 'wait-svn'},
        ])
        assert restarted['svn']['ok'] and not restarted['svn']['cancelled'] and restarted['svn']['launchRequests'] == 1, restarted['svn']
        print('PASS fixed popup geometry/right-aligned buttons at 3 scales, stop during generation/ready result and retry')
        print('PASS SVN GUI menus, drafts, current/all pages, duplicates, blank/untitled, cancellation and failures')


if __name__ == '__main__':
    main()
