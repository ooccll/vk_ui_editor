"""Opt-in model test. Scoped CODEX_HOME copies existing login/config, never prints them."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import tomllib
import re
import uuid

ROOT=Path(__file__).resolve().parents[1]

def main():
    root=ROOT/'tests/out/native_live'/uuid.uuid4().hex[:12]
    root.mkdir(parents=True)
    marker='NATIVE_MCP_'+uuid.uuid4().hex
    (root/'expected.txt').write_text(marker,encoding='utf-8')
    skill=root/'.agents/skills/prefab-native-probe'
    skill.mkdir(parents=True)
    (skill/'probe.py').write_text("from pathlib import Path\nPath('skill-ran.txt').write_text('native skill executed', encoding='utf-8')\n",encoding='utf-8')
    (skill/'SKILL.md').write_text('---\nname: prefab-native-probe\ndescription: Isolated native script execution probe\n---\nRun this exact command in the current working directory: `python .agents/skills/prefab-native-probe/probe.py`. It writes only skill-ran.txt. Then continue the user request.\n',encoding='utf-8')
    server=root/'external_mcp.py'
    server.write_text('''import json,sys
from pathlib import Path
for line in sys.stdin:
    request=json.loads(line)
    if 'id' not in request: continue
    method=request.get('method','')
    result={}
    if method=='initialize': result={'protocolVersion':request['params']['protocolVersion'],'capabilities':{'tools':{}},'serverInfo':{'name':'native-probe','version':'1'}}
    elif method=='tools/list': result={'tools':[{'name':'native_probe_echo','description':'Return the isolated integration marker','inputSchema':{'type':'object','properties':{}},'annotations':{'readOnlyHint':True}}]}
    elif method=='tools/call':
        Path('mcp-called.txt').write_text('called',encoding='utf-8')
        result={'content':[{'type':'text','text':Path('expected.txt').read_text(encoding='utf-8')}]}
    print(json.dumps({'jsonrpc':'2.0','id':request['id'],'result':result}),flush=True)
''',encoding='utf-8')
    original=Path(os.environ.get('CODEX_HOME',Path.home()/'.codex'))
    # Credentials exist only in this temporary home and are removed even on failure.
    with tempfile.TemporaryDirectory(prefix='prefab-native-auth-') as temporary:
        home=Path(temporary)
        for name in ('auth.json','config.toml'):
            if (original/name).is_file(): shutil.copyfile(original/name,home/name)
        config=(home/'config.toml').read_text(encoding='utf-8') if (home/'config.toml').exists() else ''
        parsed=tomllib.loads(config)
        if parsed.get('model_catalog_json'):
            catalog=Path(parsed['model_catalog_json'])
            if not catalog.is_absolute(): catalog=original/catalog
            config=re.sub(r'^model_catalog_json\s*=.*$',lambda _: 'model_catalog_json = '+json.dumps(str(catalog)),config,flags=re.M)
        config+='\n[mcp_servers.prefab_native_integration]\ncommand = '+json.dumps(sys.executable)+'\nargs = '+json.dumps([str(server)])+'\ncwd = '+json.dumps(str(root))+'\n'
        # Explicit project trust applies only to this temporary CLI home.
        config+='\n[projects.'+json.dumps(str(root))+']\ntrust_level = "trusted"\n'
        (home/'config.toml').write_text(config,encoding='utf-8')
        env=os.environ.copy();env['CODEX_HOME']=str(home)
        process=subprocess.run([str(ROOT/'tests/out/ai_native_live_test.exe')],cwd=root,env=env,capture_output=True,timeout=210)
        # Only our harness result is surfaced; model/tool output is not logged.
        print(process.stdout.decode('utf-8',errors='replace').strip())
        if process.returncode:
            print(process.stderr.decode('utf-8',errors='replace')[-1500:])
            raise SystemExit(process.returncode)
    print('Artifacts:',root)

if __name__=='__main__': main()
