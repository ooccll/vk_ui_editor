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
        mui.mkdir(parents=True)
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
        command(SVN, 'add', prefabs, project / 'settings', mui, '--parents')
        command(SVN, 'commit', wc, '-m', 'isolated GUI baseline')

        def run(name, actions=(), **kwargs):
            write(a, fixture('甲')); write(b, fixture('乙'))
            return tabs.run(exe, name, [{'frame': 1, 'op': 'svn-no-launch'}] + list(actions),
                            root=prefabs, source=a, reset=False, frames=kwargs.pop('frames', 45), **kwargs)

        def submit(frame=12, all=False):
            return tabs.click(frame, 'menu-svn') + tabs.click(frame + 5, 'menu-svn-all' if all else 'menu-svn-current') + [
                {'frame': frame + 10, 'op': 'wait-svn'}]

        menu = run('menu_labels', tabs.click(6, 'menu-svn'))
        assert {'menu-svn-current', 'menu-svn-all'} <= set(menu['controls'])
        assert menu['controls']['menu-export'][0] < menu['controls']['menu-svn'][0] < menu['controls']['menu-run'][0]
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
        for scale in (1.5, 2):
            r = run('menu_dpi_' + str(scale), tabs.click(6, 'menu-svn'), scale=scale)
            assert r['controls']['menu-svn-current'][3] <= r['controls']['menu-svn-all'][1]
        print('PASS SVN GUI menus, drafts, current/all pages, duplicates, blank/untitled, cancellation and failures')


if __name__ == '__main__':
    main()
