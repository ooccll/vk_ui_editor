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
import time
import uuid

ROOT = Path(__file__).resolve().parents[1]
BASE = 'https://github.com/ooccll/vk-ui-editor-releases'


def manifest(path, version='2.0.0'):
    return dict(schemaVersion=1, version=version, sourceCommit='1'*40, size=path.stat().st_size,
                sha256=hashlib.sha256(path.read_bytes()).hexdigest(), notes='修复问题\n支持更新',
                downloadUrl=f'{BASE}/releases/download/v{version}/vk_ui_editor.exe',
                releaseUrl=f'{BASE}/releases/tag/v{version}')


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
               '-municode','-Igui_imgui','-Ithird_party/nlohmann','tests/update_driver.cpp',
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
    assert not any(schedule[k] for k in ('before','overlap','duringInstall','disabled'))
    assert schedule['next']==600500
    checks.append('controllable clock, repeated checks, install exclusion and disabled builds')
    run('fetch',url='http://127.0.0.1/update.json',ok=False)
    started=time.monotonic()
    run('fetch',url='https://192.0.2.1/update.json',cancel=True,ok=False)
    assert time.monotonic()-started < 10
    checks.append('HTTPS required and cancellation interrupts blocked requests')

    kernel=ctypes.WinDLL('kernel32',use_last_error=True)
    kernel.CreateFileW.argtypes=[wintypes.LPCWSTR,wintypes.DWORD,wintypes.DWORD,ctypes.c_void_p,wintypes.DWORD,wintypes.DWORD,wintypes.HANDLE]
    kernel.CreateFileW.restype=wintypes.HANDLE
    kernel.CloseHandle.argtypes=[wintypes.HANDLE]

    def install(name,candidate,locked=False,read_only=False,expect_success=True):
        directory=work/name/'中文 路径';directory.mkdir(parents=True)
        target=directory/'工具.exe';shutil.copyfile(old,target)
        if read_only: target.chmod(0o444)
        config=directory/'config.json'
        config.write_text(json.dumps(dict(candidate=str(candidate),release=manifest(candidate))),encoding='utf-8')
        result_path=Path(run('result-path',path=str(target))['path'])
        handle=None
        if locked:
            handle=kernel.CreateFileW(str(target),0x80000000,1|4,None,3,0,None)
            assert handle not in (None,ctypes.c_void_p(-1).value)
        try:
            before=hashlib.sha256(target.read_bytes()).hexdigest()
            p=subprocess.run([str(target),'install',str(config),'带空格 参数','quote"value','C:\trailing\\'],
                             cwd=directory,env=env,capture_output=True,timeout=15)
            assert p.returncode==0,(p.returncode,p.stderr)
            deadline=time.monotonic()+20
            marker=Path(str(config)+'.started')
            while time.monotonic()<deadline:
                if result_path.exists() and len(marker.read_text(encoding='utf-8').splitlines())>=2:break
                time.sleep(.05)
            result=json.loads(result_path.read_text(encoding='utf-8'))
            lines=marker.read_text(encoding='utf-8').splitlines()
            assert len(lines)==2,lines
            assert json.loads(lines[0][4:]) == json.loads(lines[1][4:]),lines
            if not expect_success:
                assert not result['ok'] and lines[1].startswith('old '),result
                assert hashlib.sha256(target.read_bytes()).hexdigest()==before
            else:
                assert result['ok'] and lines[1].startswith('new '),(result,lines)
                assert target.read_bytes()==candidate.read_bytes()
                assert Path(result['backup']).read_bytes()==old.read_bytes()
            return result
        finally:
            if handle:kernel.CloseHandle(handle)
            if read_only:target.chmod(0o666)
    install('success',new)
    checks.append('actual helper replacement, backup, Unicode paths, arguments and working directory')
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
    checks.append('new executable launch failure restores and restarts backup')
    # Read-only is detected by the helper before ReplaceFile, with no damage.
    install('readonly',new,read_only=True,expect_success=False)
    checks.append('read-only installation preserves old executable')
    (work/'report.json').write_text(json.dumps(checks,indent=2),encoding='utf-8')
    for check in checks: print('PASS',check)
    print('Report:',work/'report.json')


if __name__=='__main__':main()
