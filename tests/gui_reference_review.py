"""Production reference-review gates and pixel coordinate regression tests."""
import base64
import io
import json
import os
from pathlib import Path
from PIL import Image
import gui_ai_panel as ai
import gui_workspace_tabs as tabs
from gui_inspector_edit import node, label, ref

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'tests/out/reference_review'


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    root = OUT / 'project/assets/Prefab'
    root.mkdir(parents=True, exist_ok=True)
    source = root / 'Review.prefab'
    data = [{'__type__': 'cc.Prefab', 'data': ref(1)}, node('Root', children=(2, 4)),
            node('Pattern', parent=1, components=(3,)),
            {'__type__': 'cc.Sprite', 'node': ref(2), '_enabled': True,
             '_spriteFrame': {'__uuid__': ai.RESOURCE_UUID}, '_type': 0, '_sizeMode': 0},
            node('Title', parent=1, components=(5,)), label(4, 'TITLE')]
    data[1]['_contentSize'].update(width=1600, height=900)
    data[2]['_contentSize'].update(width=64, height=64)
    data[4]['_trs']['array'][0] = 250
    source.write_text(json.dumps(data), encoding='utf-8')
    texture = root.parent / 'Texture/pattern.png'
    texture.parent.mkdir(parents=True, exist_ok=True)
    pattern = Image.new('RGBA', (64, 64))
    for y in range(64):
        for x in range(64):
            pattern.putpixel((x, y), (x * 4, y * 4, (x ^ y) * 4, 255))
    pattern.save(texture)
    meta = {'uuid': '81000000-0000-4000-8000-000000000000', 'importer': 'texture', 'type': 'sprite', 'subMetas': {
        'pattern': {'uuid': ai.RESOURCE_UUID, 'rawTextureUuid': '81000000-0000-4000-8000-000000000000',
                    'width': 64, 'height': 64, 'rawWidth': 64, 'rawHeight': 64, 'trimX': 0, 'trimY': 0,
                    'offsetX': 0, 'offsetY': 0, 'trimType': 'auto'}}}
    texture.with_suffix('.png.meta').write_text(json.dumps(meta), encoding='utf-8')
    reference = Image.new('RGBA', (1600, 900))
    reference.paste(pattern, (768, 418))
    reference_path = OUT / 'reference.png'
    reference.save(reference_path)
    tabs.OUT = OUT
    os.environ['PREFAB_AI_DISABLE_DISCOVERY'] = '1'
    os.environ['PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR'] = str(OUT / 'bridge')
    exe = ROOT / 'gui_imgui/build/vk_ui_editor_debug.exe'

    def command(frame, name, **parameters):
        return ai.call(frame, 'execute_command', command=name, parameters=parameters)

    def register(frame, groups=None):
        return command(frame, 'reference.review.register', reference={'id': -2}, scope={'id': 1},
                       groups=groups or [{'key': 'pattern', 'nodes': [{'id': 2}], 'checks': ['position']},
                                         {'key': 'title', 'nodes': [{'id': 4}], 'checks': ['position', 'center']}])

    def capture(frame, group, **kw):
        if group == 'title':
            kw.setdefault('zoom', 4)
        return command(frame, 'reference.review.capture', reviewId='review-1', group=group, **kw)

    def submit(frame, group, evidence, verdict='matched', dx=0):
        checks = ['position'] if group == 'pattern' else ['position', 'center']
        return command(frame, 'reference.review.submit', reviewId='review-1', group=group,
                       evidenceIds=[f'reference-evidence-{evidence}'], assessments=[{
                           'check': c, 'verdict': verdict, 'deviation': {'x': dx, 'y': 0, 'spacing': None},
                           'basis': 'Deterministic fixture pixel comparison'} for c in checks])

    def run(name, actions, before=()):
        expanded=[]
        for entry in actions:
            if entry.get('tool')=='prefab_apply_operations':
                read=ai.call(entry['frame'],'execute_command',command='node.query',parameters={'detail':'compact','include':['layout']},requestId='preread-'+str(entry['frame']))
                read['allQueryPages']=True;expanded.append(read)
            expanded.append(entry)
        actions=expanded
        report = tabs.run(exe, name, [ai.action(3, 'drop-files', target='preview-view', paths=[str(reference_path)])]
            + list(before) + [ai.action(6, 'ai-test-begin')] + actions, root=root, source=source, reset=False,
            frames=max(a['frame'] for a in actions) + 8)
        assert json.loads(source.read_text()) == data
        return [r for r in ai.responses(report) if not r.get('requestId','').startswith('preread-')]

    r = run('coverage_and_judgement', [register(9), ai.call(11, 'finish_task'), capture(13, 'pattern'),
        ai.call(15, 'finish_task'), submit(17, 'pattern', 1), ai.call(19, 'finish_task'),
        capture(21, 'title', zoom=4), submit(23, 'title', 2, 'unknown', None), ai.call(25, 'capture_screenshot'),
        ai.call(27, 'finish_task'), submit(29, 'title', 2, 'matched', 2), submit(31, 'title', 2), ai.call(33, 'finish_task')])
    for i in (1, 3, 5, 9):
        assert r[i]['error']['code'] == 'verification_required', (i, r[i])
    assert not r[10]['ok'], 'Nonzero declared deviation must not pass'
    assert r[-1]['ok'], r[-1]
    images = [Image.open(io.BytesIO(base64.b64decode(c['data']))).convert('RGBA') for c in r[2]['content'] if c['type'] == 'image']
    rect = r[2]['rect']; box = (rect['left'], rect['top'], rect['left'] + rect['width'], rect['top'] + rect['height'])
    expected = reference.crop(box)
    assert images[1].tobytes() == expected.tobytes(), 'Source coordinate crop differs'
    assert images[0].tobytes() == expected.tobytes(), 'UI crop has reference overlay or coordinate padding'

    r = run('stale_and_finish_flag', [register(9), capture(11, 'pattern'), submit(13, 'pattern', 1),
        capture(15, 'title'), submit(17, 'title', 2),
        ai.call(19, 'apply_operations', finishEditing=True, operations=[{'op': 'set_property', 'object': {'id': 4}, 'path': '/@position/x', 'value': 252}]),
        submit(21, 'title', 2), ai.call(23, 'get_properties', object={'id': 4}), ai.call(24, 'capture_node_screenshot', object={'id': 4}), ai.call(25, 'finish_editing'), ai.call(27, 'finish_task'),
        capture(29, 'pattern'), submit(31, 'pattern', 3), capture(33, 'title'), submit(35, 'title', 4), ai.call(37, 'finish_task')])
    assert not r[5]['editingFinished']
    assert not r[6]['ok']
    assert r[9]['error']['code'] == r[10]['error']['code'] == 'verification_required'
    assert r[-1]['ok'], r[-1]

    r = run('reference_change_and_partial_crop', [register(9), capture(11, 'pattern', rect={'left': 768, 'top': 418, 'width': 4, 'height': 4}),
        submit(13, 'pattern', 1), capture(15, 'pattern'),
        command(17, 'reference.update', object={'id': -2}, x=10), submit(19, 'pattern', 2), ai.call(21, 'finish_task')])
    assert not r[2]['ok'] and not r[5]['ok'] and not r[6]['ok']
    r = run('scope_must_be_complete', [register(9, [{'key': 'partial', 'nodes': [{'id': 2}], 'checks': ['position']}])])
    assert not r[0]['ok'] and r[0]['missing'][0]['id'] == 4
    bridge_capture = capture(12, 'pattern')
    bridge_capture.update(bridge=True, label='pair')
    report = tabs.run(exe, 'mcp_image_delivery', [ai.action(3, 'drop-files', target='preview-view', paths=[str(reference_path)]),
        ai.action(6, 'ai-test-begin'), register(9), bridge_capture,
        ai.action(20, 'ai-test-take-result', label='pair')], root=root, source=source, reset=False, frames=28)
    delivered = next(e for e in report['events'] if e['op'] == 'ai-test-take-result')
    assert delivered['ready'] and not delivered['result']['isError']
    assert len([c for c in delivered['result']['content'] if c['type'] == 'image' and c.get('data')]) == 2

    r = run('reference_transform_and_zoom', [register(9),
        command(11, 'reference.update', object={'id': -2}, x=100, y=-50, width=800, height=450, opacity=0.1, visible=False),
        capture(14, 'pattern', rect={'left': 880, 'top': 480, 'width': 40, 'height': 40}, zoom=2)])
    assert r[-1]['ok'], r[-1].get('error')
    blocks = [c for c in r[-1]['content'] if c['type'] == 'image']
    mapped = Image.open(io.BytesIO(base64.b64decode(blocks[1]['data']))).convert('RGBA')
    assert mapped.size == (80, 80)
    # Source pattern [768,832) maps to [884,916), y=[484,516),
    # independent of display opacity/visibility. Each native output pixel is doubled.
    assert mapped.getpixel((8, 8)) == (2, 2, 2, 255)
    assert mapped.getpixel((9, 9)) == mapped.getpixel((8, 8))
    assert mapped.getpixel((7, 7))[3] == 0

    r = run('reference_under_transformed_parent', [register(9),
        command(11, 'reference.move', object={'id': -2}, target={'id': 2}, placement='child'),
        ai.edit(13, {'x': 2, 'y': 2, 'z': 1}, node=2, path='/@scale'),
        capture(16, 'pattern', rect={'left': 730, 'top': 380, 'width': 140, 'height': 140})])
    assert r[-1]['ok'], r[-1].get('error')
    assert r[-1]['referenceMapping']['linear'] == [2, 0, 0, 2]

    r = run('undo_redo_invalidates', [register(9), capture(11, 'pattern'), submit(13, 'pattern', 1),
        ai.edit(15, 5, node=2, path='/@position/x'), ai.action(17, 'undo'), submit(19, 'pattern', 1),
        ai.action(21, 'redo'), submit(23, 'pattern', 1)])
    assert not r[-1]['ok'] and not r[-2]['ok']
    r = run('resource_refresh_invalidates', [register(9), capture(11, 'pattern'), submit(13, 'pattern', 1),
        ai.action(15, 'workspace-load-invalidate'), submit(18, 'pattern', 1)])
    assert not r[-1]['ok']
    r = run('text_requires_focused_image', [register(9), capture(11, 'title', zoom=1), submit(13, 'title', 1),
        capture(15, 'title', targets=[{'id': 4}], zoom=4), submit(17, 'title', 2)])
    assert not r[2]['ok'] and r[2]['missingTextDetails'][0]['object']['id'] == 4
    assert r[-1]['ok']
    second_register = register(10)
    second_register['args']['parameters']['reference']['id'] = -3
    second_capture = capture(16, 'pattern')
    second_capture['args']['parameters']['reviewId'] = 'review-2'
    r = run('multiple_reference_identity', [register(9), second_register, capture(12, 'pattern'),
        command(14, 'reference.update', object={'id': -3}, x=10), second_capture, submit(18, 'pattern', 1)],
        before=[ai.action(4, 'drop-files', target='preview-view', paths=[str(reference_path)])])
    assert r[4]['referenceMapping']['worldAnchor'][0] - r[2]['referenceMapping']['worldAnchor'][0] == 10
    assert not r[-1]['ok']
    print('PASS reference review: pixels, coverage, judgements, stale state and every finish gate')


if __name__ == '__main__':
    main()
