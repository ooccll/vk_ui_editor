"""Native collector + real, isolated SVN working copies; never commits to a real repository."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import ctypes

ROOT = Path(__file__).resolve().parents[1]
EXE = ROOT / 'tests/out/svn_commit_driver.exe'
SVN = shutil.which('svn')
ADMIN = str(Path(SVN).with_name('svnadmin.exe'))


def command(*args):
    p = subprocess.run([str(x) for x in args], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                       creationflags=subprocess.CREATE_NO_WINDOW, timeout=120)
    assert p.returncode == 0, (args, p.stdout.decode('utf-8', 'replace'), p.stderr.decode('utf-8', 'replace'))
    return p.stdout.decode('utf-8', 'replace')


def write(path, text='fixture'):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(text, ensure_ascii=False) if isinstance(text, (dict, list)) else text, encoding='utf-8')
    return path


def check_meta_collection(run, tmp):
    project = tmp / 'META 工程/tools/CocosCreator/project'
    assets = project / 'assets'
    mui = project.parents[2] / 'client/mui'
    prefab = write(assets / 'Prefab/Test.prefab', [
        {'__uuid__': uid} for uid in ('frame', 'frame', 'nested-frame', 'texture-frame', 'anim',
                                     'legacy-object', 'legacy-array', 'missing', 'missing', 'stale')])
    write(mui / 'Prefab/Test.prefab.ccreator')
    atlas = write(mui / 'UIAtlas2/Panel.plist')
    atlas_meta = write(Path(str(atlas) + '.meta'), {'uuid': 'atlas', 'subMetas': {
        'sprite.png': {'uuid': 'frame', 'subMetas': {'nested': {'uuid': 'nested-frame'}}}}})
    companions = {atlas, atlas_meta}
    for ext in ('.png', '.json', '.ktx'):
        resource = write(atlas.with_suffix(ext))
        companions.update((resource, write(Path(str(resource) + '.meta'), {'uuid': 'panel' + ext})))
    source = write(project / 'UIAtlas2/Panel/source.png')
    texture = write(assets / 'Texture/独立.png')
    texture_meta = write(Path(str(texture) + '.meta'), {'uuid': 'texture', 'subMetas': {
        'sprite': {'uuid': 'texture-frame'}}})
    anim = write(assets / 'Animation/Test.anim', [{'__uuid__': uid} for uid in ('frame', 'anim', 'missing-anim')])
    write(Path(str(anim) + '.meta'), {'uuid': 'anim'})
    old_object = write(assets / 'Legacy/object.png')
    old_array = write(assets / 'Legacy/array.png')
    unrelated = write(assets / 'Unrelated/no.png')
    write(Path(str(unrelated) + '.meta'), {'uuid': 'unrelated'})
    mapping = write(project / 'library/uuid-to-mtime.json', {
        'frame': {'relativePath': 'Unrelated/no.png'},  # Actual META takes precedence.
        'legacy-object': {'relativePath': 'assets/Legacy/object.png'},
        'legacy-array': [0, 'Legacy/array.png'], 'stale': [0, 'Legacy/deleted.png']})
    index = write(mui / 'Lua/Tab/UISpriteNameToFileTab.lua', 'unchanged game mapping')
    bad_asset = write(assets / 'Unrelated/bad.png')
    bad_meta = write(Path(str(bad_asset) + '.meta'), '{broken')
    clashes = [write(assets / ('Unrelated/' + name + '.png')) for name in ('duplicate-a', 'duplicate-b')]
    for path in clashes:
        write(Path(str(path) + '.meta'), {'uuid': 'conflict'})

    # Mount the real game atlas directory, alias it, and include a directory cycle.
    # Remove junctions explicitly before TemporaryDirectory cleanup.
    junctions = []
    try:
        for link, target in ((assets / 'UIAtlas2', mui / 'UIAtlas2'),
                             (assets / 'ZZAtlasAlias', mui / 'UIAtlas2'),
                             (mui / 'UIAtlas2/loop', assets)):
            command('cmd', '/c', 'mklink', '/J', link, target)
            junctions.append(link)
        before = {path: path.read_bytes() for path in (prefab, atlas_meta, mapping, index)}
        result = run(prefabs=[prefab, prefab])
        assert result['ok'], result
        files = {Path(path).resolve() for path in result['files']}
        assert companions | {texture, texture_meta, anim, old_object, old_array} <= files, result
        assert source.parent in set(map(Path, result['directories']))
        assert unrelated not in files and not (set(clashes) & files)
        assert len(files) == len(result['files'])
        missing = [line for line in result['log'] if line.startswith('UUID 无法解析：')]
        assert len(missing) == 3 and all('引用文件：' in line for line in missing), missing
        assert any('missing-anim；' in line and str(anim) in line for line in missing), missing
        assert any('missing；' in line and str(prefab) in line for line in missing), missing
        assert sum(str(bad_meta) in line for line in result['log']) == 1
        assert sum(text == '正在扫描资源 META…' for _, text in result['progress']) == 1
        assert all(path.read_bytes() == data for path, data in before.items())

        stopped = run(prefabs=[prefab], cancel_progress='扫描资源 META')
        assert stopped.get('cancelled'), stopped
        conflict_prefab = write(assets / 'Prefab/Conflict.prefab', [{'__uuid__': 'conflict'}])
        write(mui / 'Prefab/Conflict.prefab.ccreator')
        conflict = run(prefabs=[conflict_prefab])
        assert not conflict['ok'] and 'UUID 对应多个资源：conflict' in conflict['error'], conflict
        assert all(str(path) in conflict['error'] for path in [conflict_prefab, *clashes]), conflict

        mapping.unlink()
        without_library = run(prefabs=[prefab])
        assert without_library['ok'], without_library
        assert companions | {texture, anim} <= {Path(path).resolve() for path in without_library['files']}
        assert sum(line.startswith('UUID 无法解析：') for line in without_library['log']) == 5
        write(mapping, '{broken')
        damaged_library = run(prefabs=[prefab])
        assert damaged_library['ok'], damaged_library
        assert sum('无法读取兼容 UUID 映射' in line for line in damaged_library['log']) == 1

        # Fresh task observes changed metadata; it must not reuse a process/global index.
        write(atlas_meta, {'uuid': 'atlas', 'subMetas': {'new.png': {'uuid': 'new-frame'}}})
        write(prefab, [{'__uuid__': 'new-frame'}, {'__uuid__': 'atlas'}, {'__uuid__': 'texture'}])
        fresh = run(prefabs=[prefab])
        assert fresh['ok'] and not any('UUID 无法解析' in line for line in fresh['log']), fresh
        assert companions | {texture} <= {Path(path).resolve() for path in fresh['files']}

        # A second project can legitimately use the same UUID for a different asset.
        other_project = tmp / '第二工程/tools/CocosCreator/project'
        other_prefab = write(other_project / 'assets/Prefab/Test.prefab', [{'__uuid__': 'new-frame'}])
        other_image = write(other_project / 'assets/Texture/Other.png')
        write(Path(str(other_image) + '.meta'), {'uuid': 'new-frame'})
        write(other_project.parents[2] / 'client/mui/Prefab/Test.prefab.ccreator')
        mixed = run(prefabs=[prefab, other_prefab])
        assert mixed['ok'] and other_image in set(map(Path, mixed['files'])), mixed
        assert sum(text == '正在扫描资源 META…' for _, text in mixed['progress']) == 2
    finally:
        for link in reversed(junctions):
            link.rmdir()
    print('PASS META priority, atlas companions, texture/animation references, junctions, cycles, diagnostics, cancellation and project isolation')


def check_dx_prefab_tables(run, checkout):
    project = checkout / 'Tools/CocosCreator/project_hd'
    product = checkout / 'JX3Native/ui'
    write(project / 'settings/creator-luacpp-support.json', {'path': '../../../JX3Native/ui'})
    prefabs = [write(project / 'assets/Prefab' / name, []) for name in ('One.prefab', 'Two.prefab')]
    for prefab in prefabs:
        write(product / 'Prefab' / (prefab.name + '.ccreator'))
    prefab_tab = write(product / 'Scheme/Case/UIPrefabTab.tab')
    view_tab = write(product / 'Scheme/Case/UIViewTab.tab')
    unrelated = write(product / 'Scheme/Case/Other.tab')
    command(SVN, 'add', checkout, '--force')
    command(SVN, 'commit', checkout, '-m', 'isolated DX baseline')

    collected = run(prefabs=prefabs)
    assert collected['ok'], collected
    files = list(map(Path, collected['files']))
    assert files.count(prefab_tab) == files.count(view_tab) == 1, collected
    write(prefab_tab, 'new prefab mapping')
    write(unrelated, 'unrelated changes')
    current = run(prefabs=prefabs[:1], prepare=True)
    assert current['ok'] and len(current['groups']) == 1, current
    assert set(map(Path, current['groups'][0]['paths'])) == {prefab_tab}, current
    write(view_tab, 'new view mapping')
    pages = run(prefabs=prefabs, prepare=True)
    assert pages['ok'] and len(pages['groups']) == 1, pages
    assert set(map(Path, pages['groups'][0]['paths'])) == {prefab_tab, view_tab}, pages
    print('PASS DX prefab and view mapping tables in current and all-page commit candidates')


def main():
    base = ROOT / 'tests/out'
    base.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='svn 中文 ') as tmp:
        tmp = Path(tmp)

        def run(**request):
            request.setdefault('svn', SVN)
            request = json.loads(json.dumps(request, default=str))
            path = write(tmp / 'request.json', request)
            return json.loads(command(EXE, path))

        def wc(name):
            repo, checkout = tmp / (name + '-repo'), tmp / name
            command(ADMIN, 'create', repo)
            command(SVN, 'checkout', repo.as_uri(), checkout)
            return checkout

        check_meta_collection(run, tmp)
        check_dx_prefab_tables(run, wc('DX 工作副本'))
        checkout = wc('工作 副本')
        project = checkout / 'tools/CocosCreator/project'
        assets = project / 'assets'
        mui = checkout / 'client/mui'
        prefab = assets / 'Prefab/甲/Same.prefab'
        other = assets / 'Prefab/乙/Same.prefab'
        image = write(assets / 'Resource/a.png')
        write(Path(str(image) + '.meta'), {'uuid': 'image'})
        atlas = write(assets / 'UIAtlas2/Panel.plist')
        write(assets / 'UIAtlas2/Panel.png')
        source = write(project / 'UIAtlas2/Panel/source.png')
        write(assets / 'Anim/test.anim', [{'__uuid__': 'atlas'}])
        write(prefab, [{'__uuid__': 'image'}, {'__uuid__': 'anim'}, {'scriptPath': 'Lua/Test.lua'}])
        write(other, [])
        write(Path(str(prefab) + '.meta'), {'uuid': 'main'})
        mirror = write(mui / 'Prefab/甲/Same.prefab.ccreator')
        write(mui / 'Prefab/乙/Same.prefab.ccreator')
        lua = write(mui / 'Lua/Test.lua', 'UIHelper.SetTexture(self, "Resource/lua.png")\nAddPrefab(PREFAB_ID.CHILD)\nUISystemMenuTab')
        write(mui / 'Lua/Tab/UISystemMenuTab.lua', 'return {}')
        dynamic = write(assets / 'Prefab/Child.prefab', [])
        write(mui / 'Lua/Def/PREFAB_ID.lua', 'CHILD = 1')
        resource = write(mui / 'Resource/lua.png')
        deleted = write(mui / 'Resource/deleted.png')
        mapping = write(project / 'library/uuid-to-mtime.json', {
            'image': {'relativePath': 'Resource/a.png'}, 'anim': [0, 'Anim/test.anim'],
            'atlas': {'relativePath': 'UIAtlas2/Panel.plist'}})
        collected = run(prefabs=[prefab, other, prefab])
        assert collected['ok'], collected
        files, directories = set(map(Path, collected['files'])), set(map(Path, collected['directories']))
        assert {prefab, other, mirror, image, atlas, lua, Path(str(image) + '.meta')} <= files
        assert {mui / 'Resource', source.parent} <= directories
        assert dynamic not in files and resource not in files and len(collected['files']) == len(files)
        command(SVN, 'add', checkout, '--force')
        command(SVN, 'commit', checkout, '-m', 'isolated fixture baseline')
        clean = run(prefabs=[prefab, other], prepare=True)
        assert clean['ok'] and not clean['groups'], clean
        write(image, 'modified')
        write(mirror, 'generated')
        new = write(assets / 'New Dir/选中@&文件.png')
        unrelated = write(new.parent / '不要添加.txt')
        folder_meta = write(Path(str(new.parent) + '.meta'), '{}')
        new_resource = write(mui / 'Resource/new/nested.png')
        command(SVN, 'delete', deleted)
        command(SVN, 'propset', 'test-property', 'changed', other)
        prepared = run(files=[image, mirror, new, other], directories=[mui / 'Resource'], prepare=True)
        assert prepared['ok'], prepared
        assert len(prepared['groups']) == 1
        paths = set(map(Path, prepared['groups'][0]['paths']))
        assert {image, mirror, new, other, new_resource, deleted, new.parent, folder_meta} <= paths, paths
        assert unrelated not in paths
        assert command(SVN, 'status', '--depth', 'empty', unrelated).startswith('?')
        assert command(SVN, 'status', '--depth', 'empty', new.as_posix() + '@').startswith('A')
        bad = run(files=[write(tmp / 'not-wc/file')], prepare=True)
        assert not bad['ok'] and '工作副本' in bad['error'], bad
        second = wc('second')
        second_file = write(second / 'second.txt')
        mixed = run(files=[image, second_file], prepare=True)
        assert mixed['ok'] and len(mixed['groups']) == 2, mixed
        mapping.unlink()
        badmap = run(prefabs=[prefab])
        assert badmap['ok'] and any('UUID 无法解析：anim；' in line for line in badmap['log']), badmap
        assert image in set(map(Path, badmap['files'])), badmap
        # Verify the actual CreateProcess argument boundary and UTF-16 no-BOM path file.
        launch_log = tmp / 'launch.json'
        os.environ['SVN_TEST_LAUNCH_LOG'] = str(launch_log)
        launched = run(files=[new], prepare=True, launch=True)
        assert launched['ok'], launched
        captured = json.loads(launch_log.read_text(encoding='utf-8'))
        assert captured['paths'].splitlines()[0] == str(new)
        assert not captured['paths'].startswith('\ufeff') and 'file:///' in captured['message']
        assert not Path(captured['directory']).exists()
        assert ' /pathfile:"' in captured['raw'] and ' /logmsgfile:"' in captured['raw'], captured
        assert '"/pathfile:' not in captured['raw'] and '"/logmsgfile:' not in captured['raw']
        reported_prefab = r'G:\HD\sword3-products\tools\CocosCreator\project\assets\Prefab\MainCity\MainCityPvp\WidgetEnemyPlayerCell.prefab'
        temp_lists = tmp / '中文 临时清单'; temp_lists.mkdir()
        old_temp = {k: os.environ.get(k) for k in ('TMP', 'TEMP')}
        try:
            for k in old_temp: os.environ[k] = str(temp_lists)
            quoted = run(commit_paths=[reported_prefab, str(new)], message='中文说明\n第二行')
            assert quoted['ok'], quoted
            captured = json.loads(launch_log.read_text(encoding='utf-8'))
            assert captured['paths'].splitlines() == [reported_prefab, str(new)], captured
            assert captured['message'] == '中文说明\n第二行'
            assert '中文 临时清单' in captured['raw'] and not Path(captured['directory']).exists()
        finally:
            for k, v in old_temp.items():
                if v is None: os.environ.pop(k, None)
                else: os.environ[k] = v
        missing_tool = run(files=[image], prepare=True, svn=tmp / 'missing.exe')
        assert not missing_tool['ok'] and '无法启动 SVN' in missing_tool['error']
        os.environ['SVN_TEST_PROCESS_MODE'] = 'xml'
        malformed = run(files=[image], prepare=True, svn=EXE)
        assert not malformed['ok'] and 'XML' in malformed['error'], malformed
        os.environ['SVN_TEST_PROCESS_MODE'] = 'timeout'
        timed_out = run(files=[image], prepare=True, svn=EXE, timeout_ms=100)
        assert not timed_out['ok'] and '超时' in timed_out['error'], timed_out
        os.environ.pop('SVN_TEST_PROCESS_MODE')
        launch_failed = run(files=[image], prepare=True, launch=True, tortoise=tmp / 'missing.exe')
        assert not launch_failed['ok'] and '无法启动 TortoiseSVN' in launch_failed['error']
        expected_update = [
            checkout / 'tools/CocosCreator/project',
            checkout / 'tools/CocosCreator/engine',
            checkout / 'client/mui',
            checkout / 'client/ui/Scheme',
            checkout / 'client/ui/Script/common',
        ]
        update_targets = run(update=True, game_root=checkout)
        assert update_targets['ok'], update_targets
        assert [Path(p) for p in update_targets['update_targets']] == expected_update, update_targets
        os.environ['SVN_TEST_LAUNCH_LOG'] = str(launch_log)
        update_launched = run(update=True, game_root=checkout, launch_update=True, tortoise=EXE)
        assert update_launched['ok'], update_launched
        captured_update = json.loads(launch_log.read_text(encoding='utf-8'))
        assert captured_update['command'] == 'update', captured_update
        assert [Path(p) for p in captured_update['paths']] == expected_update, captured_update
        trailing = str(checkout / '中文 空格目录') + '\\'
        update_quoted = run(update=True, game_root=checkout, launch_update=True, tortoise=EXE,
                            update_paths=[trailing, reported_prefab, str(checkout) + '\\'])
        assert update_quoted['ok'], update_quoted
        captured_update = json.loads(launch_log.read_text(encoding='utf-8'))
        assert captured_update['paths'] == [trailing, reported_prefab, str(checkout) + '\\'], captured_update
        assert ' /path:"' in captured_update['raw'] and '"/path:' not in captured_update['raw']
        # Prove the former argv-only test missed this: the old quoting must now fail equality.
        old_raw = subprocess.list2cmdline([str(EXE)]) + ' /command:update ' + subprocess.list2cmdline(['/path:' + trailing])
        p = subprocess.run(old_raw, capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW, timeout=10)
        assert p.returncode == 0
        old_capture = json.loads(launch_log.read_text(encoding='utf-8'))
        assert old_capture['paths'] != [trailing], old_capture
        update_failed = run(update=True, game_root=checkout, launch_update=True, tortoise=tmp / 'missing.exe')
        assert not update_failed['ok'] and '无法启动 TortoiseSVN' in update_failed['error'], update_failed
        expected_commit = [
            project / 'assets', project / 'UIAtlas', project / 'UIAtlas2',
            project / 'packages', project / 'Tools',
            checkout / 'tools/CocosCreator/engine/cocos2d',
            checkout / 'tools/CocosCreator/engine/editor',
            checkout / 'tools/CocosCreator/engine/modules.json',
            checkout / 'client/mui', checkout / 'client/ui/Script/common', checkout / 'client/ui/Scheme',
        ]
        commit_targets = run(directory_commit=True, game_root=checkout / 'unused/..')
        assert commit_targets['ok'], commit_targets
        assert [Path(p) for p in commit_targets['commit_targets']] == expected_commit, commit_targets
        commit_launched = run(directory_commit=True, game_root=checkout, launch_directory_commit=True, tortoise=EXE)
        assert commit_launched['ok'], commit_launched
        captured_commit = json.loads(launch_log.read_text(encoding='utf-8'))
        assert captured_commit['command'] == 'commit', captured_commit
        assert [Path(p) for p in captured_commit['paths']] == expected_commit, captured_commit
        assert captured_commit['message'] == '' and captured_commit['closeonend'] == '0', captured_commit
        assert ' /logmsg:"" /closeonend:0' in captured_commit['raw'], captured_commit
        assert '/pathfile:' not in captured_commit['raw'] and '/logmsgfile:' not in captured_commit['raw']
        commit_quoted = run(directory_commit=True, game_root=checkout, launch_directory_commit=True, tortoise=EXE,
                            directory_commit_paths=[trailing, reported_prefab, str(checkout) + '\\'])
        assert commit_quoted['ok'], commit_quoted
        captured_commit = json.loads(launch_log.read_text(encoding='utf-8'))
        assert captured_commit['paths'] == [trailing, reported_prefab, str(checkout) + '\\'], captured_commit
        assert ' /path:"' in captured_commit['raw'] and '"/path:' not in captured_commit['raw'], captured_commit
        for tortoise, error in [(tmp / 'missing.exe', '无法启动 TortoiseSVN'), ('', '未找到 TortoiseProc.exe')]:
            failed = run(directory_commit=True, game_root=checkout, launch_directory_commit=True, tortoise=tortoise)
            assert not failed['ok'] and error in failed['error'], failed
        scan_stopped = run(prefabs=[prefab], cancel_progress='收集关联资源')
        assert scan_stopped.get('cancelled'), scan_stopped
        marker = tmp / 'process.pid'
        os.environ['SVN_TEST_PROCESS_MODE'] = 'cancel-read'
        os.environ['SVN_TEST_PROCESS_MARKER'] = str(marker)
        began = time.monotonic()
        query_stopped = run(files=[image], prepare=True, svn=EXE, cancel_after_ms=20, cancel_marker=marker)
        assert query_stopped.get('cancelled') and time.monotonic() - began < 3, query_stopped
        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        kernel.OpenProcess.restype = ctypes.c_void_p
        kernel.GetExitCodeProcess.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_ulong)]
        kernel.CloseHandle.argtypes = [ctypes.c_void_p]
        handle = kernel.OpenProcess(0x1000, False, int(marker.read_text()))
        if handle:
            code = ctypes.c_ulong(); assert kernel.GetExitCodeProcess(handle, ctypes.byref(code)) and code.value != 259
            kernel.CloseHandle(handle)
        marker.unlink()
        os.environ['SVN_TEST_PROCESS_MODE'] = 'slow-add'
        os.environ['SVN_TEST_REAL_SVN'] = SVN
        writing = write(assets / 'pending.png')
        add_stopped = run(files=[writing], prepare=True, svn=EXE, cancel_after_ms=20, cancel_marker=marker)
        assert add_stopped.get('cancelled'), add_stopped
        assert Path(str(marker) + '.finished').read_text() == '0'
        os.environ.pop('SVN_TEST_PROCESS_MODE')
        assert command(SVN, 'status', '--depth', 'empty', writing).startswith('A')
        restarted = run(files=[writing], prepare=True)
        assert restarted['ok'] and restarted['groups'], restarted
        print('PASS scan cancellation, running query termination, in-flight Add completion and retry')
        print('PASS native collection, deduplication, no dynamic children, SVN states, scoped add, multi-repository and launch encoding')
        print('PASS missing executable, malformed XML, timeout and launch failure')
        print('PASS update targets, Tortoise update command encoding and launch failure')
        print('PASS Cocos Commit targets/order, empty message, command quoting and launch failures')


if __name__ == '__main__':
    main()
