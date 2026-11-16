"""Real Win32 updater tests in disposable copies; never publishes or replaces a real install."""
import argparse
import ctypes
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time
import uuid

ROOT = Path(__file__).resolve().parents[1]
BASE = 'https://github.com/ooccll/vk-ui-editor-releases'


def manifest(path, version='2.0.0'):
    return dict(schemaVersion=1, version=version, sourceCommit='1'*40, size=path.stat().st_size,
                sha256=hashlib.sha256(path.read_bytes()).hexdigest(), notes='修复问题\n支持更新',
                downloadUrl=f'{BASE}/releases/download/v{version}/vk_ui_editor.exe',
                releaseUrl=f'{BASE}/releases/tag/v{version}')


def cleanup_cases(work, old, env, run, kernel):
    def fixture(name, target_name='工具.exe'):
        directory=work/name/'中文 清理目录';directory.mkdir(parents=True)
        target=directory/target_name;shutil.copyfile(old,target)
        receipt=Path(run('result-path',path=str(target))['path'])
        receipt.parent.mkdir(parents=True,exist_ok=True)
        pending=receipt.parent/'backup-cleanup.json'
        return directory,target,receipt,pending

    def startup(target,ready=True,**fields):
        p=subprocess.run([str(target)],input=json.dumps(dict(op='startup',ready=ready,**fields)),encoding='utf-8',
                         capture_output=True,env=env,timeout=15)
        assert p.returncode==0,(p.stdout,p.stderr)
        return json.loads(p.stdout)

    def success(receipt):
        # Legacy helpers only supplied ok/message/backup; the backup field is
        # deliberately outside this install and must never drive deletion.
        receipt.write_text(json.dumps(dict(ok=True,message='已更新至 2.0.0',backup=str(old))),encoding='utf-8')

    directory,target,receipt,pending=fixture('cleanup-scope')
    owned=directory/'.vk-previous-4000000000-1.exe';shutil.copyfile(old,owned)
    keep=[]
    for name in ('.vk-previous-wrong-1.exe','.vk-previous-4000000000-2.exe.bak','.vk-previous-4000000000--3.exe',
                 '.vk-update-4000000000-4.exe'):
        path=directory/name;shutil.copyfile(old,path);keep.append(path)
    foreign=directory/'.vk-previous-4000000000-5.exe';shutil.copyfile(sys.executable,foreign);keep.append(foreign)
    invalid=directory/'.vk-previous-4000000000-6.exe';invalid.write_text('not an executable');keep.append(invalid)
    hardlink=directory/'.vk-previous-4000000000-7.exe';os.link(target,hardlink);keep.append(hardlink)
    subdir=directory/'.vk-previous-4000000000-8.exe';subdir.mkdir();keep.append(subdir)
    nested=subdir/'.vk-previous-4000000000-9.exe';shutil.copyfile(old,nested);keep.append(nested)
    symbolic=directory/'.vk-previous-4000000000-10.exe'
    try:
        symbolic.symlink_to(old);keep.append(symbolic)
    except OSError as error:
        print('SKIP symbolic-link fixture:',error,flush=True)
    before={path:path.read_bytes() for path in keep if path.is_file()}
    startup(target)
    assert owned.exists(), 'No update receipt must not initiate cleanup'
    success(receipt)
    startup(target,ready=False)
    assert owned.exists() and receipt.exists(), 'Reading a result is not a successful first frame'
    result=startup(target,statusAfterRead='正在检查更新…')
    assert result['status']=='正在检查更新…'
    assert not owned.exists() and not receipt.exists() and not pending.exists()
    assert all(path.exists() for path in keep)
    assert all(path.read_bytes()==data for path,data in before.items()) and old.exists()
    startup(target) # Repeated cleanup is a no-op.

    directory,target,receipt,pending=fixture('cleanup-current-exe','.vk-previous-4000000000-20.exe')
    other=directory/'.vk-previous-4000000000-21.exe';shutil.copyfile(old,other)
    success(receipt);startup(target)
    assert target.exists() and not other.exists()

    directory,target,receipt,pending=fixture('cleanup-retry')
    locked=directory/'.vk-previous-4000000000-30.exe';shutil.copyfile(old,locked)
    readonly=directory/'.vk-previous-4000000000-31.exe';shutil.copyfile(old,readonly);readonly.chmod(0o444)
    handle=kernel.CreateFileW(str(locked),0x80000000,1,None,3,0,None)
    assert handle not in (None,ctypes.c_void_p(-1).value)
    try:
        success(receipt);result=startup(target)
        assert locked.exists() and readonly.exists() and pending.exists()
        assert '下次启动重试' in result['log'] and result['status']=='已更新至 2.0.0'
        assert len(json.loads(pending.read_text(encoding='utf-8'))['errors'])==2
    finally:
        kernel.CloseHandle(handle);readonly.chmod(0o666)
    # Windows paths remain the same installation even if launched with another case.
    data=json.loads(pending.read_text(encoding='utf-8'));data['target']=str(target).swapcase()
    pending.write_text(json.dumps(data),encoding='utf-8')
    startup(target)
    assert not locked.exists() and not readonly.exists() and not pending.exists()

    directory,target,receipt,pending=fixture('cleanup-live-process')
    sleeper=subprocess.Popen([sys.executable,'-c','import time; time.sleep(20)'],creationflags=subprocess.CREATE_NO_WINDOW)
    active=directory/f'.vk-previous-{sleeper.pid}-40.exe';shutil.copyfile(old,active)
    try:
        success(receipt);startup(target)
        assert active.exists() and pending.exists()
    finally:
        sleeper.terminate();sleeper.wait(timeout=5)
    startup(target)
    assert not active.exists() and not pending.exists()

    directory,target,receipt,pending=fixture('cleanup-install-lock')
    owned=directory/'.vk-previous-4000000000-50.exe';shutil.copyfile(old,owned);success(receipt)
    kernel.CreateMutexW.argtypes=[ctypes.c_void_p,wintypes.BOOL,wintypes.LPCWSTR]
    kernel.CreateMutexW.restype=wintypes.HANDLE
    kernel.ReleaseMutex.argtypes=[wintypes.HANDLE]
    mutex=kernel.CreateMutexW(None,True,'Local\\VKEditorUpdate-'+receipt.parent.name)
    assert mutex
    try:
        result=startup(target)
        assert not result['startupCleanupDone'] and owned.exists() and receipt.exists()
    finally:
        kernel.ReleaseMutex(mutex);kernel.CloseHandle(mutex)
    startup(target)
    assert not owned.exists() and not receipt.exists()

    directory,target,receipt,pending=fixture('cleanup-failed-recovery')
    owned=directory/'.vk-previous-4000000000-60.exe';shutil.copyfile(old,owned)
    pending.write_text(json.dumps(dict(target=str(target))),encoding='utf-8')
    receipt.write_text(json.dumps(dict(ok=False,rollbackSucceeded=False,message='恢复失败')),encoding='utf-8')
    startup(target)
    assert owned.exists() and not pending.exists()
    # A confirmed rollback receipt authorizes retries just like a successful update.
    receipt.write_text(json.dumps(dict(ok=False,rollbackSucceeded=True,message='更新失败，已恢复旧版')),encoding='utf-8')
    startup(target)
    assert not owned.exists() and not receipt.exists()


def notes_cases(run, exe):
    release=manifest(exe,'2.1.0')
    release['notes']='- 最新变更\n  保留缩进\n中文说明'
    entries=[dict(version=v,notes='- '+v+' 的变更\n第二行') for v in ('1.0.4','2.0.0','1.0.10','1.0.9','1.1.0','1.0.3')]
    release['history']=entries
    result=run('notes',value=release,current='1.0.3')
    selected=[dict(version='2.1.0',notes=release['notes'])]+sorted(entries[:-1],key=lambda e:tuple(map(int,e['version'].split('.'))),reverse=True)
    expected='\n\n'.join('v'+e['version']+'\n'+e['notes'] for e in selected)
    assert result['hasHistory'] and result['text']==expected
    all_expected='\n\n'.join('v'+e['version']+'\n'+e['notes'] for e in
                            [dict(version='2.1.0',notes=release['notes'])]+
                            sorted(entries,key=lambda e:tuple(map(int,e['version'].split('.'))),reverse=True))
    assert result['allText']==all_expected
    assert result['manifest']['notes']==release['notes'] and result['manifest']['schemaVersion']==1
    assert run('notes',value=result['manifest'],current='1.0.3')['text']==expected
    adjacent=run('notes',value=release,current='2.0.0')
    assert adjacent['text']=='v2.1.0\n'+release['notes']
    assert adjacent['allText']==all_expected # Includes installed and older versions.
    numeric=run('notes',value=release,current='1.0.9')['text']
    assert 'v1.0.10\n' in numeric and 'v1.0.9\n' not in numeric
    for current in ('2.1.0','3.0.0'):
        installed=run('notes',value=release,current=current)
        assert installed['text']=='' and installed['allText']==all_expected
    legacy={k:v for k,v in release.items() if k!='history'}
    fallback=run('notes',value=legacy,current='1.0.3')
    assert not fallback['hasHistory'] and '历史更新说明不可用' in fallback['text']
    assert fallback['text'].endswith('v2.1.0\n'+release['notes'])
    assert fallback['allText']==fallback['text']
    empty=run('notes',value={**legacy,'history':[]},current='1.0.3')
    assert empty['allText']==empty['text']=='v2.1.0\n'+release['notes']
    invalid=[None,{},[None],[dict(version='1.0.9')],[dict(version='1.0.9',notes=5)],
             [dict(version='1.0.0',notes='old')],[dict(version='1.00.9',notes='bad')],
             [dict(version='2.1.0',notes='same')],[dict(version='3.0.0',notes='future')],
             entries+[entries[0]],[dict(version='1.0.9',notes=' ')],
             [dict(version='1.0.9',notes='中'*(128*1024//3))]]
    for history in invalid:
        bad=run('notes',value={**legacy,'history':history},current='1.0.3')
        assert not bad['hasHistory'] and bad['text']==fallback['text']
        assert bad['allText']==fallback['allText']
        assert bad['manifest']['downloadUrl']==release['downloadUrl'] and bad['manifest']['sha256']==release['sha256']
    boundary={**legacy,'notes':'N','history':[dict(version='1.0.9',notes='x'*(128*1024-len('v2.1.0\nN\n\nv1.0.9\n')))]}
    limit=run('notes',value=boundary,current='1.0.3')
    assert limit['hasHistory'] and len(limit['text'].encode('utf-8'))==128*1024
    boundary['history'][0]['notes']+='x'
    assert not run('notes',value=boundary,current='1.0.3')['hasHistory']


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--release', type=Path, required=True)
    args = parser.parse_args()
    work = ROOT / 'tests/out/app_update' / uuid.uuid4().hex[:10]
    work.mkdir(parents=True)
    env = dict(os.environ, LOCALAPPDATA=str(work / '用户缓存'))
    resource = work / 'version.rc'
    source_rc = (ROOT/'gui_imgui/app_icon.rc').read_text(encoding='utf-8')
    source_rc = source_rc[source_rc.index('1 VERSIONINFO'):].replace('VK_EDITOR_VERSION_RESOURCE','2,0,0,0').replace('VK_EDITOR_VERSION','"2.0.0"')
    resource.write_text(source_rc,encoding='utf-8')
    res = work / 'version.res'
    subprocess.run(['zig','rc','-Fo',str(res),str(resource)],cwd=ROOT,check=True)
    old, new = work/'old.exe', work/'new.exe'
    command = ['zig','c++','-target','x86_64-windows-gnu','-mcpu=baseline','-std=c++17','-O0',
               '-municode','-DEDITOR_UPDATE_TESTS','-Igui_imgui','-Ithird_party/nlohmann','tests/update_driver.cpp',
               'gui_imgui/app_update.cpp',str(res),'-lwinhttp','-lbcrypt','-lversion','-lshell32']
    subprocess.run(command+['-o',str(old)],cwd=ROOT,check=True,timeout=180)
    subprocess.run(command+['-DUPDATE_TEST_NEW','-o',str(new)],cwd=ROOT,check=True,timeout=180)
    checks=[]

    def run(op, ok=True, **fields):
        p = subprocess.run([str(old)],input=json.dumps(dict(op=op,**fields)),encoding='utf-8',
                           capture_output=True,env=env,timeout=30)
        result=json.loads(p.stdout)
        assert result['ok'] == ok,(op,result)
        return result

    for a,b,less in [('1.0.9','1.0.10',True),('2.0.0','1.9.9',False),('1.0.0','1.0.0',False)]:
        assert run('compare',a=a,b=b)['less'] == less
    for value in ['v1.0.0','1.0','1.2.3.4','1.02.0','65536.0.0','-1.0.0']:
        run('compare',a=value,b='1.0.0',ok=False)
    checks.append('numeric versions, equality, downgrade and malformed versions')
    release = manifest(new)
    run('manifest',value=release)
    for key,value in [('schemaVersion',2),('sha256','0'*63),('sourceCommit','bad'),
                      ('size',0),('size',256*1024*1024+1),('downloadUrl','https://example.com/tool.exe'),
                      ('releaseUrl',BASE+'/releases/tag/v3.0.0'),('notes','a'*(128*1024+1))]:
        run('manifest',value={**release,key:value},ok=False)
    checks.append('strict manifest, official fixed download and size limits')
    notes_cases(run,new)
    checks.append('cumulative and full history notes, installed versions, numeric order, legacy fallback, malformed history and size limits')
    run('validate',path=str(new),release=release)
    for key,value in [('sha256','0'*64),('size',release['size']+1)]:
        run('validate',path=str(new),release={**release,key:value},ok=False)
    wrong=manifest(new,'2.0.1');run('validate',path=str(new),release=wrong,ok=False)
    run('validate',path=str(work/'missing.exe'),release=release,ok=False)
    import re
    local_version=re.search(r'VK_EDITOR_VERSION "([^"]+)"',(ROOT/'gui_imgui/app_version.h').read_text()).group(1)
    run('validate',path=str(args.release.resolve()),release=manifest(args.release,local_version))
    checks.append('size, hash, embedded version, missing file, real release resource')
    current=list(map(int,local_version.split('.')))
    for index in (2,1,0):
        if current[index]<65535:
            current[index]+=1
            for tail in range(index+1,3):current[tail]=0
            break
    schedule=run('schedule',release=manifest(new,'.'.join(map(str,current))))
    assert schedule['due'] and schedule['dueAgain'] and schedule['available']
    assert schedule['cancelRace'] and schedule['silentFailure']
    assert schedule['checkSucceeded'] and schedule['failedCheckWithCachedRelease']
    assert not any(schedule[k] for k in ('before','overlap','duringInstall','disabled'))
    assert schedule['next']==600500
    for version,available in (('.'.join(map(str,current)),True),(local_version,False),('0.0.0',False)):
        value=manifest(new,version)
        retained=run('schedule',release=value)
        assert retained['checkSucceeded'] and retained['available']==available
        assert retained['latest']==value
        assert retained['checkFailed'] and retained['latestAfterFailure']==value
        assert retained['availableAfterFailure']==available
    checks.append('controllable clock, repeated checks, install exclusion, disabled builds and retained history after equal/older checks or failure')
    run('fetch',url='http://127.0.0.1/update.json',ok=False)
    started=time.monotonic()
    run('fetch',url='https://192.0.2.1/update.json',cancel=True,ok=False)
    assert time.monotonic()-started < 10
    checks.append('HTTPS required and cancellation interrupts blocked requests')

    kernel=ctypes.WinDLL('kernel32',use_last_error=True)
    kernel.CreateFileW.argtypes=[wintypes.LPCWSTR,wintypes.DWORD,wintypes.DWORD,ctypes.c_void_p,wintypes.DWORD,wintypes.DWORD,wintypes.HANDLE]
    kernel.CreateFileW.restype=wintypes.HANDLE
    kernel.CloseHandle.argtypes=[wintypes.HANDLE]

    def install(name,candidate,locked=False,read_only=False,expect_success=True,failure='',startup_ready=True,history=None):
        directory=work/name/'中文 路径';directory.mkdir(parents=True)
        target=directory/'工具.exe';shutil.copyfile(old,target)
        if read_only: target.chmod(0o444)
        config=directory/'config.json'
        release=manifest(candidate)
        if history is not None:release['history']=history
        config.write_text(json.dumps(dict(candidate=str(candidate),release=release,startupReady=startup_ready)),encoding='utf-8')
        result_path=Path(run('result-path',path=str(target))['path'])
        history=[directory/f'.vk-previous-4000000000-{n}.exe' for n in (1,2)]
        for path in history:shutil.copyfile(old,path)
        helper_done=directory/'helper-done.json'
        install_env=dict(env,VK_UPDATE_TEST_FAILURE=failure,VK_UPDATE_TEST_REPORT=str(helper_done))
        handle=None
        if locked:
            handle=kernel.CreateFileW(str(target),0x80000000,1|4,None,3,0,None)
            assert handle not in (None,ctypes.c_void_p(-1).value)
        try:
            before=hashlib.sha256(target.read_bytes()).hexdigest()
            p=subprocess.run([str(target),'install',str(config),'带空格 参数','quote"value','C:\trailing\\'],
                             cwd=directory,env=install_env,capture_output=True,timeout=15)
            assert p.returncode==0,(p.returncode,p.stderr)
            deadline=time.monotonic()+20
            marker=Path(str(config)+'.started')
            startup_path=Path(str(config)+'.startup')
            expected_starts=1 if failure else 2
            while time.monotonic()<deadline:
                if (helper_done.exists() and (startup_path.exists() if expect_success else result_path.exists()) and
                        len(marker.read_text(encoding='utf-8').splitlines())>=expected_starts):break
                time.sleep(.05)
            assert helper_done.exists(),name
            startup=json.loads(startup_path.read_text(encoding='utf-8')) if expect_success else None
            result=startup['receipt'] if startup else json.loads(result_path.read_text(encoding='utf-8'))
            lines=marker.read_text(encoding='utf-8').splitlines()
            assert len(lines)==expected_starts,lines
            if expected_starts==2:assert json.loads(lines[0][4:]) == json.loads(lines[1][4:]),lines
            if not expect_success:
                assert not result['ok'],result
                if failure:
                    assert not result['rollbackSucceeded'],result
                    assert Path(result['backup']).read_bytes()==old.read_bytes()
                    assert all(path.exists() for path in history)
                    assert not (result_path.parent/'backup-cleanup.json').exists()
                    assert hashlib.sha256(target.read_bytes()).hexdigest()==(hashlib.sha256(candidate.read_bytes()).hexdigest() if failure=='restore' else before)
                else:
                    assert lines[1].startswith('old '),result
                    assert hashlib.sha256(target.read_bytes()).hexdigest()==before
                    assert result['rollbackSucceeded'] == (not locked and not read_only),result
                    if result['rollbackSucceeded']:
                        assert not Path(result['backup']).exists()
                        assert not any(path.exists() for path in history)
                    else:assert all(path.exists() for path in history)
            else:
                assert result['ok'] and lines[1].startswith('new '),(result,lines)
                assert target.read_bytes()==candidate.read_bytes()
                assert startup['backupBeforeStartup']
                if startup_ready:
                    assert not Path(result['backup']).exists()
                    assert not any(path.exists() for path in history)
                    assert not (result_path.parent/'backup-cleanup.json').exists()
                else:
                    assert Path(result['backup']).read_bytes()==old.read_bytes()
                    assert all(path.exists() for path in history)
                    p=subprocess.run([str(target)],input=json.dumps(dict(op='startup')),encoding='utf-8',capture_output=True,env=env,timeout=10)
                    assert p.returncode==0,p.stdout
                    assert not Path(result['backup']).exists() and not any(path.exists() for path in history)
            return result
        finally:
            if handle:kernel.CloseHandle(handle)
            if read_only:target.chmod(0o666)
    install('success',new)
    install('success-with-history',new,history=[dict(version='1.0.1',notes='- 保留历史说明的更新任务')])
    install('deferred-startup',new,startup_ready=False)
    checks.append('actual helper replacement, cleanup after startup, historical backups, Unicode paths, arguments and working directory')
    install('locked',new,locked=True,expect_success=False)
    checks.append('other instance lock preserves old executable and restarts old version')
    # Keep a valid resource section but use an unsupported machine type. Windows
    # can verify the version/hash, but CreateProcess must fail after replacement.
    import struct
    unsupported=work/'unsupported.exe';data=bytearray(new.read_bytes())
    pe=struct.unpack_from('<I',data,0x3c)[0];struct.pack_into('<H',data,pe+4,0x0200)
    unsupported.write_bytes(data)
    run('validate',path=str(unsupported),release=manifest(unsupported))
    install('rollback',unsupported,expect_success=False)
    install('rollback-failed',unsupported,expect_success=False,failure='restore')
    install('restart-failed',unsupported,expect_success=False,failure='restart')
    checks.append('rollback cleanup without old-app support; failed recovery or restart preserves backups')
    # Read-only is detected by the helper before ReplaceFile, with no damage.
    install('readonly',new,read_only=True,expect_success=False)
    checks.append('read-only installation preserves old executable')
    cleanup_cases(work,old,env,run,kernel)
    checks.append('cleanup scope, legacy receipts, deferred startup, links, locks, permissions, live PIDs, retries and failed recovery')
    (work/'report.json').write_text(json.dumps(checks,indent=2),encoding='utf-8')
    for check in checks: print('PASS',check)
    print('Report:',work/'report.json')


if __name__=='__main__':main()
