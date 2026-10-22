"""Compare broad full queries with staged compact queries on an isolated real prefab."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import gui_workspace_tabs as tabs
from gui_ai_commands import action, command

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'tests/out/query_benchmark'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--project', type=Path, required=True)
    parser.add_argument('--source', type=Path, required=True)
    args = parser.parse_args()
    original = args.source.read_bytes()
    assets = OUT / 'project/assets'
    prefabs = assets / 'Prefab'
    prefabs.mkdir(parents=True, exist_ok=True)
    source = prefabs / args.source.name
    source.write_bytes(original)
    for name in ['Fonts', 'Texture', 'UIAtlas2', 'Animation', 'Tab']:
        link, target = assets / name, args.project / 'assets' / name
        if not link.exists():
            def quote(p):
                return "'" + str(p).replace("'", "''") + "'"
            subprocess.run(['powershell.exe', '-NoProfile', '-Command',
                            f'New-Item -ItemType Junction -Path {quote(link)} -Target {quote(target)} | Out-Null'], check=True)
    os.environ['PREFAB_AI_DISABLE_DISCOVERY'] = '1'
    os.environ['PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR'] = str(OUT / 'bridge')
    tabs.OUT = OUT
    props = [{'keys': ['position']}, {'component': 'cc.Widget', 'keys': ['bottom']},
             {'component': 'cc.Layout', 'keys': ['spacingX']}]
    def select(ids):
        return {'any': [{'field': 'id', 'op': 'exact', 'value': i} for i in ids]}
    def query(frame, p):
        return command(frame, 'node.query', p, allQueryPages=True, omitExpectedRevision=True)
    changes = [{'op': 'set_property', 'object': {'id': i}, 'path': path, 'value': value}
               for i, path, value in [(25, '/@position', {'x': 28, 'y': 145, 'z': 0}),
                                      (54, '/@position', {'x': 0, 'y': 0, 'z': 0}),
                                      (129, '/_N$spacingX', 30), (130, '/_bottom', 20)]]
    read = {'select': select([25, 26, 54, 73]), 'include': ['layout', 'positionControl'], 'properties': props}
    verify = {'select': select([25, 26, 27, 54, 55, 58, 59, 62, 68, 73, 74, 75, 79, 118, 119, 123]), 'properties': props}
    reports = {}
    for compact in [False, True]:
        mode = 'compact' if compact else 'full'
        locate = {'detail': mode, 'limit': 200}
        if not compact:
            locate['include'] = ['layout', 'positionControl', 'text']
        actions = [action(4, 'ai-test-begin'), query(7, locate), query(10, dict(read, detail=mode)),
                   command(13, 'property.apply', {'operations': changes}),
                   query(16, dict(verify, detail=mode, include=['layout'] if compact else ['layout', 'positionControl', 'text'])),
                   action(20, 'ai-test-state')]
        report = tabs.run(ROOT / 'gui_imgui/build/vk_ui_editor_debug.exe', mode, actions,
                          source=source, root=prefabs, frames=28, reset=False)
        events = [e for e in report['events'] if e.get('pages')]
        pages = [p for e in events for p in e['pages']]
        assert all(p['ok'] and p['responseBytes'] <= 16384 for p in pages)
        assert all(not e['pages'][-1]['hasMore'] for e in events)
        phase_ids = [[n['id'] for p in e['pages'] for n in p['nodes']] for e in events]
        assert all(len(ids) == len(set(ids)) for ids in phase_ids)
        reports[mode] = {'textBytes': sum(p['responseBytes'] for p in pages), 'queryCalls': len(pages),
                         'queryEditorMs': sum(e['toolMs'] for e in events), 'phaseNodeIds': phase_ids,
                         'document': report['document']}
        assert source.read_bytes() == original
    assert reports['full']['phaseNodeIds'] == reports['compact']['phaseNodeIds']
    assert reports['full']['document'] == reports['compact']['document']
    for report in reports.values():
        report.pop('document')
        report.pop('phaseNodeIds')
    reports['reduction'] = 1 - reports['compact']['textBytes'] / reports['full']['textBytes']
    reports['sourceSha256'] = hashlib.sha256(original).hexdigest()
    (OUT / 'summary.json').write_text(json.dumps(reports, ensure_ascii=False, indent=2), encoding='utf-8')
    print(json.dumps(reports, ensure_ascii=True))
    assert reports['reduction'] >= .5, 'Query byte reduction below target'
    assert args.source.read_bytes() == original


if __name__ == '__main__':
    main()
