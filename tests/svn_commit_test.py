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
        assert not badmap['ok'] and '缺少映射' in badmap['error'], badmap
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


if __name__ == '__main__':
    main()
