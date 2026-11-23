"""Verify display order against the installed Creator, plus inheritance fixtures."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'tests/out/inspector_order'


def run(args, **kwargs):
    result = subprocess.run([str(a) for a in args], cwd=ROOT, capture_output=True,
                            text=True, encoding='utf-8', timeout=60, **kwargs)
    assert result.returncode == 0, result.stdout + result.stderr
    return result


def embedded(file, delimiter):
    return json.loads(re.search(r'R"' + delimiter + r'\((.*)\)' + delimiter + '"',
                               file.read_text(encoding='utf-8')).group(1))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--engine', type=Path, default=Path('G:/HD/sword3-products/tools/CocosCreator/engine'))
    parser.add_argument('--project', type=Path, default=Path('G:/HD/sword3-products/tools/CocosCreator/project'))
    parser.add_argument('--creator', type=Path, default=Path('C:/ProgramData/cocos/editors/Creator/2.4.9/CocosCreator.exe'))
    args = parser.parse_args()
    resources = args.creator.parent / 'resources'
    OUT.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env['ELECTRON_RUN_AS_NODE'] = '1'
    captured = OUT / 'captured.json'
    run([args.creator, ROOT / 'tools/capture_inspector_order.js', resources, args.project, captured], env=env)
    baseline = json.loads((ROOT / 'tools/inspector_order_baseline.json').read_text(encoding='utf-8'))
    assert json.loads(captured.read_text(encoding='utf-8')) == baseline, 'Local Creator/project Inspector baseline changed'

    schema, order, audit = OUT / 'schema.h', OUT / 'order.h', OUT / 'audit.json'
    command = ['node', ROOT / 'tools/generate_inspector_schema.js', args.engine, args.project,
               '--creator-resources', resources, '--output', schema, '--order-output', order, '--order-audit', audit]
    run(command)
    assert schema.read_bytes() == (ROOT / 'gui_imgui/inspector_schema_data.h').read_bytes(), 'Order extraction changed serialization metadata'
    assert order.read_bytes() == (ROOT / 'gui_imgui/inspector_order_data.h').read_bytes(), 'Regenerate display order'
    orders = embedded(order, 'ORDER')
    catalog = embedded(schema, 'COMPS')
    review = json.loads(audit.read_text(encoding='utf-8'))
    non_addable = {'cc.MissingScript', 'cc.StudioWidget', 'cc.TiledLayer'}
    assert len(catalog) == 71 and set(orders) == {c['type'] for c in catalog} | non_addable | {'cc.Node'}
    assert orders['cc.MissingScript'] == ['__scriptAsset']
    assert orders['cc.StudioWidget'] == orders['cc.Widget']
    assert orders['cc.TiledLayer'] == ['materials']
    assert set(review) == set(orders)
    for type_, entry in review.items():
        assert entry['order'] == orders[type_]
        assert len(entry['order']) == len(set(entry['order'])), type_
        if entry['mode'] == 'inspector':
            assert entry['inspector'] in baseline['inspectors'], type_
        else:
            assert entry['mode'] == 'declaration', type_
    assert review['cc.ScrollView']['mode'] == 'declaration'  # Custom engine comments out the old Inspector.
    assert orders['cc.Node'][:5] == ['position', 'rotation', 'scale', 'anchorPoint', 'contentSize']
    assert orders['cc.Label'][-3:] == ['srcBlendFactor', 'dstBlendFactor', 'materials']
    assert not {'writingMode', 'columnDirection'} & set(orders['cc.Label'])
    assert orders['cc.Animation'][:3] == ['defaultClip', '_clips', 'playOnLoad']
    saved = order.read_bytes()
    run(command)
    assert order.read_bytes() == saved

    # Independent artificial declarations exercise public/private ordering,
    # mixins, custom Inspector inheritance and a child's explicit override.
    engine = OUT / 'fixture_engine'
    (engine / 'cocos2d').mkdir(parents=True, exist_ok=True)
    fixture = engine / 'cocos2d/order.js'
    fixture.write_text("""
cc.Class({name: 'cc.Component', properties: {}});
cc.Class({name: 'cc.OrderMixin', properties: {mixed: 1}});
cc.Class({name: 'cc.OrderGeneric', extends: cc.Component, mixins: [cc.OrderMixin], editor: {menu: 'Test/Generic'},
  properties: {_first: {default: [], visible: true}, second: 2, _hidden: 3}});
cc.Class({name: 'cc.OrderBase', extends: cc.Component,
  editor: {menu: 'Test/Base', inspector: 'packages://inspector/inspectors/comps/label.js'},
  properties: {fontFamily: 'Arial', fontSize: 12, string: 'text'}});
cc.Class({name: 'cc.OrderChild', extends: cc.OrderBase, editor: {menu: 'Test/Child'}, properties: {extra: 5}});
cc.Class({name: 'cc.OrderOverride', extends: cc.OrderBase,
  editor: {menu: 'Test/Override', inspector: 'packages://inspector/inspectors/comps/richtext.js'},
  properties: {extra: 5}});
cc.Class({name: 'cc.OrderExisting', extends: cc.OrderChild});
cc.Class({name: 'cc.OrderUnavailable', extends: cc.OrderChild,
  editor: {inspector: 'unpack://engine-dev/unsupported.js'}});
throw new Error('Engine source must never execute');
""", encoding='utf-8')
    run(['node', ROOT / 'tools/generate_inspector_schema.js', engine, '--output', OUT / 'fixture_schema.h',
         '--order-output', OUT / 'fixture_order.h', '--order-audit', OUT / 'fixture_audit.json'])
    fixture_orders = embedded(OUT / 'fixture_order.h', 'ORDER')
    fixture_audit = json.loads((OUT / 'fixture_audit.json').read_text(encoding='utf-8'))
    assert fixture_orders['cc.OrderGeneric'] == ['mixed', '_first', 'second']
    assert fixture_orders['cc.OrderChild'] == fixture_orders['cc.OrderBase']
    assert fixture_audit['cc.OrderChild']['owner'] == 'cc.OrderBase'
    assert fixture_orders['cc.OrderExisting'] == fixture_orders['cc.OrderBase']
    assert 'cc.OrderUnavailable' not in fixture_orders
    assert fixture_audit['cc.OrderOverride']['owner'] == 'cc.OrderOverride'
    assert fixture_orders['cc.OrderOverride'].index('useSystemFont') < fixture_orders['cc.OrderOverride'].index('cacheMode')
    assert fixture_orders['cc.OrderBase'].index('useSystemFont') > fixture_orders['cc.OrderBase'].index('cacheMode')
    custom_count = sum(v['mode'] == 'inspector' for v in review.values())
    print(f'PASS Creator display order: 74 components + Node, {custom_count} custom Inspectors, live template hashes, '
          'generic/private/mixin order, inheritance, overrides, determinism and unchanged serialization metadata')


if __name__ == '__main__':
    main()
