"""Opt-in real reference alignment. Golden is loaded ONLY after model runs finish."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import datetime

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--project', type=Path, required=True)
    parser.add_argument('--source', type=Path, required=True)
    parser.add_argument('--golden', type=Path, required=True)
    parser.add_argument('--reference', type=Path, required=True)
    parser.add_argument('--runs', type=int, default=3)
    parser.add_argument('--timeout', type=int, default=600)
    parser.add_argument('--tag', default='default')
    parser.add_argument('--exe', type=Path, default=ROOT / 'gui_imgui/build/vk_ui_editor_debug.exe')
    args = parser.parse_args()
    out = ROOT / 'tests/out/reference_review_live' / args.tag
    out.mkdir(parents=True, exist_ok=True)
    immutable = {p: hashlib.sha256(p.read_bytes()).hexdigest() for p in [args.source, args.golden, args.reference]}
    source_bytes = args.source.read_bytes()
    exe = args.exe.resolve()

    def stage(folder, data):
        assets = folder / 'project/assets'
        prefabs = assets / 'Prefab'
        prefabs.mkdir(parents=True, exist_ok=True)
        for name in ['Fonts', 'Texture', 'UIAtlas2', 'Animation', 'Tab']:
            link = assets / name
            if not link.exists():
                target = args.project / 'assets' / name
                def quote(p):
                    return "'" + str(p).replace("'", "''") + "'"
                subprocess.run(['powershell.exe', '-NoProfile', '-Command',
                    f'New-Item -ItemType Junction -Path {quote(link)} -Target {quote(target)} | Out-Null'], check=True)
        source = prefabs / args.source.name
        source.write_bytes(data)
        return prefabs, source

    def action(frame, op, **kw):
        return dict(frame=frame, op=op, **kw)

    def query(frame):
        return action(frame, 'ai-test-call', allQueryPages=True, tool='prefab_execute_command', args={
            'command': 'node.query', 'parameters': {'detail': 'compact', 'include': ['layout', 'components'], 'limit': 200}})

    def execute(folder, data, live):
        prefabs, source = stage(folder, data)
        actions = []
        if live:
            actions += [action(2, 'ai-config', provider=1, model='gpt-6.1-sol', effort='low'),
                action(3, 'drop-files', target='preview-view', paths=[str(args.reference)]),
                action(6, 'ai-prompt', text='将界面的控件位置与参考图的对齐'), action(8, 'ai-start'),
                action(9, 'ai-wait', timeoutMs=args.timeout * 1000), action(12, 'ai-test-state')]
        actions += [action(15, 'ai-test-begin'), query(18)]
        script, report = folder / 'script.json', folder / 'report.json'
        script.write_text(json.dumps(actions, ensure_ascii=False), encoding='utf-8')
        env = dict(os.environ, PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR=str(folder / 'bridge'),
                   PREFAB_PREVIEW_NODE_CLIPBOARD_FILE=str(folder / 'clipboard.json'))
        env.pop('PREFAB_AI_DISABLE_DISCOVERY', None)
        with (folder / 'process.log').open('wb') as log:
            process = subprocess.run([str(exe), '--no-auto-index', '--no-state', '--prefab-root', str(prefabs),
                '--open', str(source), '--inspect-node', '1', '--shot', str(folder / 'screen.png'),
                '--shot-frames', '23', '--edit-script', str(script), '--edit-report', str(report)],
                cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=args.timeout + 60)
        assert process.returncode == 0 and report.exists(), ('process failed', process.returncode, folder / 'process.log')
        result = json.loads(report.read_text(encoding='utf-8'))
        assert source.read_bytes() == data, 'AI wrote the isolated source unexpectedly'
        errors = [(e['op'], e['error']) for e in result['events'] if e.get('error')]
        state = next((e for e in result['events'] if e['op'] == 'ai-test-state'), None)
        query_event = next(e for e in result['events'] if e['op'] == 'ai-test-call')
        geometry = [n for page in query_event.get('pages', [query_event['result']]) for n in page.get('nodes', [])]
        assert all(page.get('ok') for page in query_event.get('pages', [query_event['result']]))
        if state:
            (folder / 'result.prefab').write_text(json.dumps(state['document'], ensure_ascii=False, indent=2), encoding='utf-8')
        audit = {'sessions': [], 'truncatedOutputs': 0}
        if live:
            def normalized(path):
                return str(path).replace('\\', '/').replace('//', '/').rstrip('/').casefold()
            logs = Path(os.environ['USERPROFILE']) / '.codex/sessions' / datetime.datetime.now().strftime('%Y/%m/%d')
            for log in logs.glob('*.jsonl'):
                with log.open(encoding='utf-8') as stream:
                    meta = json.loads(next(stream)).get('payload', {})
                    if normalized(meta.get('cwd', '')) != normalized(prefabs.resolve()):
                        continue
                    audit['sessions'].append(log.name)
                    for line in stream:
                        record = json.loads(line).get('payload', {})
                        if record.get('type') == 'custom_tool_call_output':
                            audit['truncatedOutputs'] += sum('Warning: truncated output' in item.get('text', '') for item in record.get('output', []) if isinstance(item, dict))
        return {'state': state, 'nodes': geometry, 'errors': errors, 'audit': audit}

    runs = []
    for index in range(args.runs):
        print('START real model run', index + 1, flush=True)
        runs.append(execute(out / f'run{index+1}', source_bytes, True))
        print('FINISHED real model run', index + 1, 'errors', runs[-1]['errors'], flush=True)
    golden = execute(out / 'evaluation_only', args.golden.read_bytes(), False)
    golden_doc = json.loads(args.golden.read_text(encoding='utf-8-sig'))
    visible = {n['id']: n for n in golden['nodes'] if n.get('layout', {}).get('activeInHierarchy') and
               any(golden_doc[c['__id__']].get('__type__') in ['cc.Sprite', 'cc.Label', 'cc.RichText']
                   for c in golden_doc[n['id']].get('_components', []))}
    summary = []
    for index, run in enumerate(runs):
        actual = {n['id']: n for n in run['nodes']}
        mismatches = []
        for node_id, gold in visible.items():
            for key in ['left', 'top', 'width', 'height']:
                delta = actual[node_id]['layout']['bounds'][key] - gold['layout']['bounds'][key]
                if abs(delta) > 1e-4:
                    mismatches.append({'id': node_id, 'name': gold['name'], 'field': key, 'delta': delta})
        state = run['state']
        perf = state['ai']['performance']
        query_tools = [t for t in perf.get('tools', []) if t.get('command') == 'node.query']
        metrics = {'queryCalls': len(query_tools), 'queryResponseBytes': sum(t.get('queryResponseBytes', 0) for t in query_tools),
                   'queryEditorMs': sum(t.get('editorMs', 0) for t in query_tools),
                   'volumeLimitedPages': sum(t.get('queryPageLimitedBy') == 'maxResponseBytes' for t in query_tools),
                   'queryFailures': sum(not t.get('ok') for t in query_tools),
                   'compactQueries': sum(t.get('queryDetail') == 'compact' for t in query_tools),
                   'totalMs': perf.get('session', {}).get('totalMs'), 'toolCalls': perf.get('toolCalls')}
        summary.append({'run': index + 1, 'errors': run['errors'], 'mismatches': mismatches,
                        'reviewPassed': any('已完成局部复核，AI 判断符合' in m.get('text', '') for h in state['ai'].get('histories', {}).values() for m in h), 'busy': state['ai'].get('busy'), 'metrics': metrics, 'audit': run['audit']})
    assert all(hashlib.sha256(p.read_bytes()).hexdigest() == digest for p, digest in immutable.items())
    (out / 'summary.json').write_text(json.dumps(summary, ensure_ascii=False, indent=2), encoding='utf-8')
    print(json.dumps(summary, ensure_ascii=True), flush=True)
    assert not any(r['errors'] or r['mismatches'] or not r['reviewPassed'] or r['busy'] or r['audit']['truncatedOutputs'] or not r['audit']['sessions'] for r in summary), 'Strict golden-position acceptance failed; see summary.json'


if __name__ == '__main__':
    main()
