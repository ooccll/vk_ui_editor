"""GUI incremental conversion with real SVN and PNGToKTX, confined to one fixture."""
import argparse
from pathlib import Path
import uuid
import tempfile

import gui_atlas_tools as atlas
from gui_workspace_tabs import click
from gui_texture_meta import resource_files
from texture_changes_test import command, SVN, ADMIN


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, default=atlas.ROOT / 'gui_imgui/build/vk_ui_editor_debug.exe')
    exe = parser.parse_args().exe.resolve()
    atlas.OUT = atlas.ROOT / 'tests/out/gui_texture_incremental' / uuid.uuid4().hex[:8]
    atlas.GAME = atlas.OUT / '中文工程'
    atlas.TOOLS = atlas.GAME / 'tools/CocosCreator/project/Tools'
    atlas.PROJECT = atlas.TOOLS.parent
    atlas.MUI = atlas.GAME / 'client/mui'
    atlas.SOURCE = atlas.OUT / '输入图片'
    atlas.PREFABS = atlas.PROJECT / 'assets/Prefab'
    atlas.fixture()
    folder = atlas.MUI / 'Texture/Svn'
    folder.parent.mkdir(parents=True)
    repo = atlas.OUT / 'repo'
    command(ADMIN, 'create', repo)
    command(SVN, 'checkout', repo.as_uri(), folder)
    red, green = folder / '红色.png', folder / '绿色.png'
    red.write_bytes((atlas.SOURCE / red.name).read_bytes())
    green.write_bytes((atlas.SOURCE / green.name).read_bytes())

    def run(name, confirm=False, extra=(), env=None):
        actions = [
            {'frame': 2, 'op': 'atlas-editor-open', 'directory': str(folder)},
            {'frame': 4, 'op': 'atlas-browser-wait'},
            *extra,
            {'frame': 10, 'op': 'atlas-start'},
            {'frame': 12, 'op': 'atlas-wait'},
        ]
        if confirm:
            actions += click(18, 'texture-overwrite') + [{'frame': 23, 'op': 'atlas-wait'}]
        return atlas.run(exe, name, sorted(actions, key=lambda e: e['frame']), frames=32, env=env)['atlas']

    def commit():
        command(SVN, 'add', folder, '--force')
        command(SVN, 'commit', folder, '-m', 'isolated conversion fixture')

    initial = run('svn_new_images')
    assert initial['result']['completed'] == 2 and initial['textureSelection']['mode'] == 'svn'
    repeated = run('svn_uncommitted_reconverts', confirm=True)
    assert repeated['result']['completed'] == 2
    commit()
    files = resource_files(red) + resource_files(green)
    before = {p: (p.read_bytes(), p.stat().st_mtime_ns) for p in files}
    clean = run('svn_clean_skips_without_encoder', env={'PREFAB_PREVIEW_ATLAS_TOOLS': str(atlas.OUT / 'MissingTools')})
    assert clean['starts'] == 0 and clean['result']['completed'] == 0 and clean['textureSelection']['skipped'] == 2
    assert before == {p: (p.read_bytes(), p.stat().st_mtime_ns) for p in files}
    red.write_bytes((atlas.SOURCE / '子目录/蓝色.png').read_bytes())
    pending = run('svn_only_changed_in_confirmation')
    assert {Path(p).name for p in pending['textureOverwriteExisting']} == {'红色.ktx', '红色.png.meta', '红色.ktx.meta'}
    changed = run('svn_only_changed_converts', confirm=True)
    assert changed['result']['completed'] == 1 and changed['textureSelection']['skipped'] == 1
    atlas.ktx(red.with_suffix('.ktx'), 7, 11)
    assert all(before[p] == (p.read_bytes(), p.stat().st_mtime_ns) for p in resource_files(green))
    commit()
    red.with_suffix('.ktx').unlink()
    missing = run('svn_missing_product_repaired', confirm=True)
    assert missing['result']['completed'] == 1
    command(SVN, 'revert', folder, '--depth', 'infinity')
    command(SVN, 'delete', red.with_suffix('.ktx'))
    red_before = red.read_bytes()
    blocked = run('svn_deleted_product_not_recreated')
    assert blocked['starts'] == 0 and blocked['result']['failed'] == 1
    assert not red.with_suffix('.ktx').exists() and red.read_bytes() == red_before
    stopped = atlas.run(exe, 'cancel_svn_preflight', [
        {'frame': 2, 'op': 'atlas-editor-open', 'directory': str(folder)},
        {'frame': 4, 'op': 'atlas-browser-wait'},
        {'frame': 10, 'op': 'atlas-start'},
        {'frame': 10, 'op': 'atlas-cancel'},
        {'frame': 12, 'op': 'atlas-wait'},
    ], frames=20)['atlas']
    assert stopped['starts'] == 0 and stopped['result']['cancelled']
    folder = folder.parent / 'RecordFailure'
    folder.mkdir()
    (folder / 'new.png').write_bytes((atlas.SOURCE / '绿色.png').read_bytes())
    with tempfile.TemporaryDirectory(prefix='texture-cache-') as temporary:
        cache = Path(temporary)
        (cache / 'PrefabPreview').mkdir()
        (cache / 'PrefabPreview/texture-conversions').write_bytes(b'block record directory')
        warning = run('record_write_failure_keeps_success', env={'LOCALAPPDATA': str(cache)})
    assert warning['result']['ok'] and warning['result']['completed'] == 1
    assert any('保存转换记录失败' in w for w in warning['result']['warnings'])
    assert '保存转换记录失败' in warning['textureNotice']
    atlas.ktx(folder / 'new.ktx', 16, 16)
    print('PASS SVN GUI incremental/confirmation/commit/repeat/untouched files/missing/deleted/cancel')


if __name__ == '__main__':
    main()
