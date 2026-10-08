"""Check actual ImGui row positions, conditional fields and clean documents."""
import argparse
import copy
import json
from pathlib import Path
import re
import gui_inspector_edit as gui

ROOT = Path(__file__).resolve().parents[1]


def assert_order(report, object_id, keys):
    ids = [f'{object_id}:/{key}:label' for key in keys]
    assert all(key in report['controls'] for key in ids), [key for key in ids if key not in report['controls']]
    positions = [report['controls'][key][1] for key in ids]
    assert all(a < b for a, b in zip(positions, positions[1:])), list(zip(keys, positions))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, default=ROOT / 'gui_imgui/build/prefab_gui_imgui.exe')
    args = parser.parse_args()
    gui.OUT = ROOT / 'tests/out/inspector_order/gui'
    gui.PROJECT = gui.OUT / 'project'
    gui.PREFABS = gui.PROJECT / 'assets/Prefab'
    gui.PREFABS.mkdir(parents=True, exist_ok=True)
    text = (ROOT / 'gui_imgui/inspector_schema_data.h').read_text(encoding='utf-8')
    catalog = {c['type']: c['defaults'] for c in json.loads(re.search(r'R"COMPS\((.*)\)COMPS"', text).group(1))}

    def case(name, type_, expected, updates=None, scale=1, actions=()):
        comp = copy.deepcopy(catalog[type_])
        comp.update({'__type__': type_, 'node': gui.ref(1)})
        comp.update(updates or {})
        data = [{'__type__': 'cc.Prefab', 'data': gui.ref(1)}, gui.node('Order', components=(2,)), comp]
        result, before, after = gui.run(args.exe, name, actions=actions, data=data, frames=10, scale=scale)
        assert not result['dirty'] and not result['canUndo'] and before == after
        assert result['document'] == data
        assert_order(result, 2, expected)
        return result

    label_order = ['_string', '_N$horizontalAlign', '_N$verticalAlign', '_fontSize', '_lineHeight', '_spacingX',
                   '_N$overflow', '_enableWrapText', '_N$file', '_N$fontFamily', '@enableBold', '@enableItalic',
                   '@enableUnderline', '_underlineHeight', '_N$cacheMode', '_isSystemFontUsed',
                   '_srcBlendFactor', '_dstBlendFactor', '_materials', '_writingMode']
    label = case('label_horizontal', 'cc.Label', label_order + ['unknownZ', 'unknownA'],
                 {'_string': '文字属性顺序', 'unknownZ': 7, 'unknownA': 9})
    assert '2:/_columnDirection:label' not in label['controls']
    assert_order(label, 1, ['@position', '@rotation', '@scale', '_anchorPoint', '_contentSize', '_color', '_opacity'])
    for scale in [1, 1.5, 2]:
        case(f'label_vertical_{scale}', 'cc.Label', label_order + ['_columnDirection', '_verticalCharacterSpacing',
             '_verticalColumnSpacing', 'unknownZ', 'unknownA'],
             {'_string': '文字属性顺序', '_writingMode': 1, 'unknownZ': 7, 'unknownA': 9}, scale=scale,
             actions=gui.click(2, '1:section'))
    case('sprite_filled', 'cc.Sprite', ['_spriteFrame', '_type', '_fillType', '_fillCenter', '_fillStart',
         '_fillRange', '_sizeMode', '_isTrimmedMode', '_srcBlendFactor', '_dstBlendFactor', '_materials'], {'_type': 3})
    case('button_color', 'cc.Button', ['_N$target', '_N$interactable', '_N$enableAutoGrayEffect', '_normalMaterial',
         '_grayMaterial', '_N$transition', '_N$normalColor', '_N$pressedColor', '_N$hoverColor', '_N$disabledColor',
         'duration', 'clickEvents'], {'_N$transition': 1})
    case('button_scale', 'cc.Button', ['_N$target', '_N$interactable', '_N$transition', 'duration', 'zoomScale',
         'clickEvents'], {'_N$transition': 3})
    case('layout', 'cc.Layout', ['_N$layoutType', '_resize', '_N$cellSize', '_N$startAxis', '_N$paddingLeft', '_N$paddingRight',
         '_N$paddingTop', '_N$paddingBottom', '_N$spacingX', '_N$spacingY', '_N$verticalDirection', '_N$horizontalDirection',
         '_N$affectedByScale'], {'_N$layoutType': 3})
    case('lua_bind', 'cc.LuaBind', ['bFirstOnEnter', 'scriptPath', 'variables', 'variablesTable', 'constVariables',
         'animNode', 'fadeInClips', 'fadeOutClips'])
    case('scroll_view', 'cc.ScrollView', ['_N$content', 'horizontal', 'vertical', 'inertia', 'elastic', 'bounceDuration',
         'showScrollBar', 'barMarginFromBoundary', 'barMarginForLength', 'scrollEvents', 'cancelInnerEvents',
         'bounceWhenNeeded', 'whiteSwallowTouches'])
    widget = case('widget', 'cc.Widget', ['_target', 'alignMode'])
    assert widget['controls']['2:/@isAlignTop'][1] < widget['controls']['2:/@isAlignBottom'][1]
    assert widget['controls']['2:/@isAlignHorizontalCenter'][1] < widget['controls']['2:/@isAlignVerticalCenter'][1]
    assert widget['controls']['2:/@isAlignVerticalCenter'][1] < widget['controls']['2:/_target:label'][1]
    print('PASS actual Inspector row order, conditional fields, three DPI scales and unchanged prefab bytes')


if __name__ == '__main__':
    main()
