"""Final MCP byte bounds and verification only for actually delivered query rows."""
import json
import os
from pathlib import Path
import gui_workspace_tabs as tabs
from gui_ai_commands import action, command, tool
from gui_inspector_edit import node, label, ref

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'tests/out/query_budget'


def main():
    prefabs = OUT / 'project/assets/Prefab'
    prefabs.mkdir(parents=True, exist_ok=True)
    source = prefabs / 'Budget.prefab'
    ids = list(range(2, 26))
    data = [{'__type__': 'cc.Prefab', 'data': ref(1)}, node('Root', children=ids)]
    data += [node('中文节点"' + str(i), parent=1) for i in ids]
    data[2]['_components'] = [ref(26)]
    data += [label(2, '文字')]
    data[26]['_N$overflow'] = 1
    source.write_text(json.dumps(data, ensure_ascii=False), encoding='utf-8')
    from PIL import Image
    reference = OUT / 'reference.png'
    Image.new('RGBA', (1600, 900), (30, 30, 30, 255)).save(reference)
    tabs.OUT = OUT
    os.environ['PREFAB_AI_DISABLE_DISCOVERY'] = '1'
    os.environ['PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR'] = str(OUT / 'bridge')
    exe = ROOT / 'gui_imgui/build/vk_ui_editor_debug.exe'

    def query(frame, parameters=None, **kw):
        return command(frame, 'node.query', parameters or {}, omitExpectedRevision=True, **kw)

    def run(name, actions, before=()):
        report = tabs.run(exe, name, list(before) + [action(4, 'ai-test-begin')] + actions,
                          frames=max(a['frame'] for a in actions)+7, source=source, root=prefabs, reset=False)
        assert json.loads(source.read_text(encoding='utf-8')) == data
        results = [e['result'] for e in report['events'] if e['op'] == 'ai-test-call' and 'result' in e]
        return report, results

    params = {'detail': 'compact', 'include': ['layout'], 'properties': [{'keys': ['position']}],
              'maxResponseBytes': 4096, 'limit': 200}
    changes = [{'op': 'set_property', 'object': {'id': i}, 'path': '/@position/x', 'value': i+0.125} for i in ids]
    report, r = run('page_evidence_and_replay', [command(6, 'property.apply', {'operations': changes}),
        query(8, params, record='first'), tool(10, 'get_context', args={}), tool(12, 'finish_task', args={}),
        command(14, 'property.apply', {'operations': [dict(changes[-1], value=99.5)]}),
        query(16, params, requestFrom='first'), tool(18, 'get_context', args={}),
        query(20, params, allQueryPages=True), tool(22, 'finish_task', args={})])
    first = r[1]
    assert first['hasMore'] and len(first['nodes']) < len(ids)
    assert first['verification']['detailsOmitted'] and first['evidence']['detailsOmitted']
    returned = {n['id'] for n in first['nodes']}
    pending = r[2]['verification']['documents'][0]['pending']
    assert all(n['object']['id'] not in returned for n in pending)
    assert len(pending) == 2 * len(set(ids) - returned)
    assert r[3]['error']['code'] == 'verification_required'
    assert r[5]['replayed'] and r[5]['revision'] < r[6]['revision']
    assert len(r[6]['verification']['documents'][0]['pending']) == len(ids)*2
    assert r[-1]['ok']
    pages = next(e['pages'] for e in report['events'] if e.get('pages'))
    assert len({n['id'] for p in pages for n in p['nodes']}) == len(ids)+1
    for result in [first, r[5]] + pages:
        text = json.dumps(result, ensure_ascii=False, separators=(',', ':'))
        wire = json.dumps({'content': [{'type': 'text', 'text': text}], 'isError': False}, ensure_ascii=False, separators=(',', ':')).encode('utf-8')
        assert len(wire) == result['responseBytes'] <= 4096

    bridge = query(8, params)
    bridge.update(bridge=True, label='bounded')
    report, _ = run('bridge_exact_budget', [bridge, action(15, 'ai-test-take-result', label='bounded')])
    delivered = next(e['result'] for e in report['events'] if e['op'] == 'ai-test-take-result')
    size = len(json.dumps(delivered, ensure_ascii=False, separators=(',', ':')).encode('utf-8'))
    body = json.loads(delivered['content'][0]['text'])
    assert size == body['responseBytes'] <= 4096

    _, r = run('compact_does_not_bypass_reference', [command(6, 'reference.review.register', {
        'reference': {'id': -2}, 'scope': {'id': 2}, 'groups': [{'key': 'title', 'nodes': [{'id': 2}], 'checks': ['position']}]}),
        query(7, {'detail':'compact','include':['layout']}, allQueryPages=True),
        command(8, 'property.apply', {'operations': [changes[0]]}), query(10, params, allQueryPages=True),
        tool(12, 'finish_editing', args={}), tool(14, 'finish_task', args={})],
        before=[action(2, 'drop-files', target='preview-view', paths=[str(reference)])])
    assert r[2]['ok'] and r[3]['verification']['referenceReview']['required']
    assert r[-2]['error']['code'] == r[-1]['error']['code'] == 'verification_required'

    _, r = run('fixed_metadata_budget', [command(6, 'reference.review.register', {
        'reference': {'id': -2}, 'scope': {'id': 2}, 'groups': [
            {'key': 'region' + str(i), 'nodes': [{'id': 2}], 'checks': ['position']} for i in range(40)]}),
        query(8, {'maxResponseBytes': 4096}), query(10, {'detail': 'compact', 'maxResponseBytes': 4096})],
        before=[action(2, 'drop-files', target='preview-view', paths=[str(reference)])])
    assert r[1]['error']['details']['reason'] == 'fixed_metadata'
    assert r[2]['ok'] and r[2]['verification']['referenceReview']['pendingGroupCount'] == 40

    _, r = run('oversized_node_grants_no_evidence', [command(6, 'property.apply', {'operations': [
        {'op': 'set_property', 'object': {'id': 26}, 'path': '/_string', 'value': '大文本' * 3000}]}),
        query(8, {'detail': 'compact', 'select': {'all': [{'field': 'id', 'op': 'exact', 'value': 2}]},
                  'properties': [{'component': 'cc.Label', 'keys': ['string']}], 'maxResponseBytes': 4096}),
        tool(10, 'get_context', args={})])
    assert r[1]['error']['code'] == 'query_response_too_large' and 'nodes' not in r[1]
    assert any(p['kind'] == 'properties' and p['object']['id'] == 26 for p in r[2]['verification']['documents'][0]['pending'])
    print('PASS production query budgets, exact MCP bytes, paging evidence, replay and reference isolation')


if __name__ == '__main__':
    main()
