"""Restore exact test-owned shell values without launching license/install GUIs."""
import base64
from contextlib import contextmanager
import json
import os
from pathlib import Path
import subprocess
import uuid
import winreg

ROOT = Path(__file__).resolve().parents[1]
PREFIXES = (r'Directory\shell', r'Directory\Background\shell', r'SystemFileAssociations\.png\shell')
ATLAS_KEYS = [prefix + r'\Jx3KMUIGenAtlas\command' for prefix in PREFIXES]
TEXTURE_PACKER = r'TexturePacker.SpriteSheet\shell\Open\command'
KEYS = ATLAS_KEYS + [key.removesuffix(r'\command') for key in ATLAS_KEYS] + [TEXTURE_PACKER]


def snapshot():
    result = {}
    for key in KEYS:
        with winreg.OpenKey(winreg.HKEY_CLASSES_ROOT, key) as handle:
            result[key] = winreg.QueryValueEx(handle, '')
    return result


def apply(values):
    assert set(values) <= set(KEYS)
    current = snapshot()
    changes = [{'key': key, 'value': value[0], 'kind': 'ExpandString' if value[1] == winreg.REG_EXPAND_SZ else 'String'}
               for key, value in values.items() if tuple(value) != current[key]]
    if not changes:
        return
    work = ROOT / 'tests/out/atlas_registry' / uuid.uuid4().hex
    work.mkdir(parents=True)
    request, report = work / 'request.json', work / 'result.json'
    request.write_text(json.dumps(changes, ensure_ascii=False), encoding='utf-8')
    q = lambda path: "'" + str(path).replace("'", "''") + "'"
    script = f'''
$ErrorActionPreference='Stop'
try {{
    $changes=Get-Content -LiteralPath {q(request)} -Raw -Encoding UTF8 | ConvertFrom-Json
    foreach($change in $changes) {{
        $key=[Microsoft.Win32.Registry]::ClassesRoot.OpenSubKey($change.key,$true)
        if(-not $key) {{ throw "Missing registry key: $($change.key)" }}
        try {{ $kind=[Enum]::Parse([Microsoft.Win32.RegistryValueKind],[string]$change.kind); $key.SetValue('',[string]$change.value,$kind) }} finally {{ $key.Dispose() }}
    }}
    '{{"ok":true}}' | Set-Content -LiteralPath {q(report)} -Encoding UTF8
}} catch {{
    @{{ok=$false;error=$_.Exception.Message}} | ConvertTo-Json | Set-Content -LiteralPath {q(report)} -Encoding UTF8
    exit 1
}}
'''
    env = {**os.environ, 'PREFAB_TEST_REGISTRY_SCRIPT': base64.b64encode(script.encode('utf-16-le')).decode('ascii')}
    process = subprocess.run(['powershell.exe', '-NoProfile', '-Command',
        "$p=Start-Process powershell.exe -ArgumentList @('-NoProfile','-EncodedCommand',$env:PREFAB_TEST_REGISTRY_SCRIPT) "
        "-Verb RunAs -WindowStyle Hidden -PassThru; if(-not $p.WaitForExit(30000)){throw 'Registry update timed out'}; exit $p.ExitCode"],
        env=env, capture_output=True, timeout=45)
    result = json.loads(report.read_text(encoding='utf-8-sig')) if report.exists() else {}
    assert process.returncode == 0 and result.get('ok'), (result, process.stderr.decode(errors='replace'))
    actual = snapshot()
    assert all(actual[key] == tuple(value) for key, value in values.items())


def select_fixture(tools):
    exe = tools / 'TexUnpacker/AtlasPacker.exe'
    gui = tools / 'TexturePacker/bin/TexturePackerGUI.exe'
    assert exe.is_file() and gui.is_file()
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r'SOFTWARE\code-and-web.de\TexturePacker\licensing') as licensing:
        winreg.QueryValueEx(licensing, 'agreementsAccepted')
    values = {key: (f'"{exe}" "' + ('%V' if 'Background' in key else '%1') + '"', winreg.REG_SZ) for key in ATLAS_KEYS}
    values.update({key.removesuffix(r'\command'): ('剑网三旗舰版UI - 生成图集', winreg.REG_SZ) for key in ATLAS_KEYS})
    values[TEXTURE_PACKER] = (f'"{gui}" "%1"', winreg.REG_SZ)
    apply(values)


@contextmanager
def preserve():
    before = snapshot()
    try:
        yield
    finally:
        apply(before)
        assert snapshot() == before
        print('PASS exact Atlas/TexturePacker shell registration restored', flush=True)
