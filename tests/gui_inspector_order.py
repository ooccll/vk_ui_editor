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


def assert_hidden(report, object_id, keys):
    ids = [f'{object_id}:/{key}:label' for key in keys]
    assert all(key not in report['controls'] for key in ids), [key for key in ids if key in report['controls']]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, default=ROOT / 'gui_imgui/build/vk_ui_editor_debug.exe')
    args = parser.parse_args()
    gui.OUT = ROOT / 'tests/out/inspector_order/gui'
    gui.PROJECT = gui.OUT / 'project'
    gui.PREFABS = gui.PROJECT / 'assets/Prefab'
    gui.PREFABS.mkdir(parents=True, exist_ok=True)
    text = (ROOT / 'gui_imgui/inspector_schema_data.h').read_text(encoding='utf-8')
    catalog = {c['type']: c['defaults'] for c in json.loads(re.search(r'R"COMPS\((.*)\)COMPS"', text).group(1))}

    def case(name, type_, expected, updates=None, scale=1, actions=(), frames=10):
        comp = copy.deepcopy(catalog[type_])
        comp.update({'__type__': type_, 'node': gui.ref(1)})
        comp.update(updates or {})
        data = [{'__type__': 'cc.Prefab', 'data': gui.ref(1)}, gui.node('Order', components=(2,)), comp]
        result, before, after = gui.run(args.exe, name, actions=actions, data=data, frames=frames, scale=scale)
        assert not result['dirty'] and not result['canUndo'] and before == after
        assert result['document'] == data
        assert_order(result, 2, expected)
        return result

    label_order = ['_string', '_N$horizontalAlign', '_N$verticalAlign', '_fontSize', '_lineHeight',
                   '_N$overflow', '_N$file', '_N$fontFamily', '@enableBold', '@enableItalic',
                   '@enableUnderline', '_N$cacheMode', '_isSystemFontUsed',
                   '_srcBlendFactor', '_dstBlendFactor', '_materials']
    stored = {'_columnDirection': 1, '_verticalCharacterSpacing': 7, '_verticalColumnSpacing': 9,
              '_clampSize': 21, '_batchAsBitmap': True, 'unknownValue': 'keep'}
    excluded = ['_writingMode', *stored]
    label = case('label_horizontal', 'cc.Label', label_order, {'_writingMode': 0, **stored})
    assert_hidden(label, 2, excluded + ['_spacingX', '_enableWrapText', '_underlineHeight', '_actualFontSize'])
    assert_order(label, 1, ['@position', '@rotation', '@scale', '_anchorPoint', '_contentSize', '_color', '_opacity'])
    for scale in [1, 1.5, 2]:
        vertical = case(f'label_vertical_{scale}', 'cc.Label', label_order, {'_writingMode': 1, **stored},
                        scale=scale, actions=gui.click(2, '1:section'))
        assert_hidden(vertical, 2, excluded)
    for type_, visible, hidden in [
        ('cc.Mask', ['_type', '_N$inverted'], ['_materials']),
        ('cc.Camera', ['_depth'], ['_targetTexture']),
        ('cc.ParticleSystem', ['_custom'], ['_materials']),
        ('cc.Toggle', ['checkEvents'], ['clickEvents']),
        ('cc.BlockInputEvents', [], ['legacySetting']),
    ]:
        panel = case('panel_fields_' + type_, type_, visible, {key: catalog[type_].get(key, 1) for key in hidden})
        assert_hidden(panel, 2, hidden)
    shrink_label = case('label_shrink', 'cc.Label', ['_actualFontSize', '_fontSize', '_N$overflow', '_enableWrapText',
                        '_N$fontFamily', '@enableUnderline', '_underlineHeight'],
                        {'_N$overflow': 2, '_actualFontSize': 32, '_styleFlags': 4})
    assert_hidden(shrink_label, 2, ['_spacingX'])
    resize_label = case('label_resize_height', 'cc.Label', ['_fontSize', '_N$overflow', '@enableUnderline'],
                        {'_N$overflow': 3, '_actualFontSize': 32, '_underlineHeight': 5})
    assert_hidden(resize_label, 2, ['_actualFontSize', '_enableWrapText', '_underlineHeight'])
    fonts = gui.PROJECT / 'assets/Fonts'
    fonts.mkdir(parents=True, exist_ok=True)
    for filename, importer, uuid, content in [
        ('InspectorFont.fnt', 'bitmap-font', '50000000-0000-4000-8000-000000000001', 'info face="Test" size=24\n'),
        ('InspectorFont.labelatlas', 'label-atlas', '50000000-0000-4000-8000-000000000002',
         '{"itemWidth": 12, "itemHeight": 24}'),
    ]:
        (fonts / filename).write_text(content, encoding='utf-8')
        (fonts / (filename + '.meta')).write_text(json.dumps({'importer': importer, 'uuid': uuid}), encoding='utf-8')
        bitmap = case(f'label_{importer}', 'cc.Label', ['_lineHeight', '_spacingX', '_N$overflow',
                      '_enableWrapText', '_N$file', '_isSystemFontUsed'],
                      {'_N$overflow': 1, '_N$file': {'__uuid__': uuid}, '_isSystemFontUsed': False,
                       '_styleFlags': 4, '_underlineHeight': 5}, frames=40)
        assert_hidden(bitmap, 2, ['_N$fontFamily', '@enableBold', '@enableItalic', '@enableUnderline',
                                  '_underlineHeight', '_N$cacheMode'])
    bitmap = case('label_legacy_bitmap', 'cc.Label', ['_fontSize', '_bmFontOriginalSize', '_lineHeight', '_spacingX'],
                  {'_isSystemFontUsed': False, '_bmFontOriginalSize': 24, '_styleFlags': 4})
    assert_hidden(bitmap, 2, ['@enableUnderline', '_underlineHeight', '_N$cacheMode'])
    case('richtext_system_font', 'cc.RichText', ['_N$font', '_fontFamily', '_isSystemFontUsed'])
    richtext = case('richtext_custom_font', 'cc.RichText', ['_N$font', '_isSystemFontUsed'],
                    {'_isSystemFontUsed': False, '_fontFamily': 'Arial'})
    assert_hidden(richtext, 2, ['_fontFamily'])

    fill_keys = ['_fillType', '_fillCenter', '_fillStart', '_fillRange']
    filled = case('sprite_filled', 'cc.Sprite', ['_spriteFrame', '_type', *fill_keys,
                  '_sizeMode', '_srcBlendFactor', '_dstBlendFactor', '_materials'], {'_type': 3})
    assert_hidden(filled, 2, ['_isTrimmedMode'])
    simple = case('sprite_simple', 'cc.Sprite', ['_spriteFrame', '_type', '_sizeMode', '_isTrimmedMode'])
    assert_hidden(simple, 2, fill_keys)
    mask_base = ['_type', '_N$inverted']
    stencil = ['_N$alphaThreshold', '_spriteFrame']
    mask_values = {'_segments': 37, '_N$alphaThreshold': 0.5, '_spriteFrame': {'__uuid__': gui.SPRITE_UUID}}
    for mode, expected, hidden in [(0, [], ['_segments', *stencil]), (1, ['_segments'], stencil),
                                   (2, stencil, ['_segments'])]:
        mask = case(f'mask_type_{mode}', 'cc.Mask', mask_base + expected, {**mask_values, '_type': mode})
        assert_hidden(mask, 2, hidden)
    auto_gray = '_N$enableAutoGrayEffect'
    material_keys = ['_normalMaterial', '_grayMaterial']
    materials = {'_normalMaterial': {'__uuid__': '40000000-0000-4000-8000-000000000001'},
                 '_grayMaterial': {'__uuid__': '40000000-0000-4000-8000-000000000002'}}
    button = case('button_none', 'cc.Button', ['_N$target', '_N$interactable', auto_gray, '_N$transition',
                  'clickEvents'], materials)
    assert_hidden(button, 2, material_keys)
    # Toggle the actual checkbox and check that both stored material references survive.
    data = button['document']
    actions = gui.click(2, '1:section') + gui.click(5, f'2:/{auto_gray}')
    enabled, before, after = gui.run(args.exe, 'button_enable_gray', data=data, actions=actions, frames=12)
    expected = copy.deepcopy(data)
    expected[2][auto_gray] = True
    assert enabled['document'] == expected and enabled['dirty'] and enabled['canUndo'] and before == after
    assert_order(enabled, 2, [auto_gray, *material_keys, '_N$transition'])

    case('button_color', 'cc.Button', ['_N$target', '_N$interactable', auto_gray, *material_keys,
         '_N$transition', '_N$normalColor', '_N$pressedColor', '_N$hoverColor', '_N$disabledColor',
         'duration', 'clickEvents'], {'_N$transition': 1, auto_gray: True})
    case('button_scale', 'cc.Button', ['_N$target', '_N$interactable', '_N$transition', 'duration', 'zoomScale',
         'clickEvents'], {'_N$transition': 3})
    sprite_gray = {**materials, auto_gray: True, '_N$transition': 2}
    case('button_sprite_without_disabled', 'cc.Button', [auto_gray, *material_keys, '_N$transition',
         '_N$disabledSprite'], sprite_gray)
    sprite_with_disabled = {**sprite_gray, '_N$disabledSprite': {'__uuid__': gui.SPRITE_UUID}}
    assigned = case('button_sprite_with_disabled', 'cc.Button', ['_N$transition', '_N$disabledSprite'],
                    sprite_with_disabled)
    assert_hidden(assigned, 2, [auto_gray, *material_keys])
    case('toggle_sprite_gray_on', 'cc.Toggle', [auto_gray, *material_keys, '_N$transition', '_N$disabledSprite'],
         sprite_with_disabled)
    toggle_off = case('toggle_sprite_gray_off', 'cc.Toggle', [auto_gray, '_N$transition', '_N$disabledSprite'],
                      {**sprite_with_disabled, auto_gray: False})
    assert_hidden(toggle_off, 2, material_keys)
    layout_values = {
        '_N$cellSize': {'__type__': 'cc.Size', 'width': 77, 'height': 55},
        '_N$startAxis': 1, '_N$paddingLeft': 11, '_N$paddingRight': 12,
        '_N$paddingTop': 13, '_N$paddingBottom': 14, '_N$spacingX': 15,
        '_N$spacingY': 16, '_N$verticalDirection': 0, '_N$horizontalDirection': 1,
        '_N$affectedByScale': True,
    }
    layout_keys = ['_N$layoutType', '_resize', '_N$cellSize', '_N$startAxis',
                   '_N$paddingLeft', '_N$paddingRight', '_N$paddingTop', '_N$paddingBottom',
                   '_N$spacingX', '_N$spacingY', '_N$verticalDirection', '_N$horizontalDirection',
                   '_N$affectedByScale']

    def layout_expected(kind, resize):
        # Explicit Cocos mode matrix; reject extra controls as well as missing ones.
        indices = {
            0: [0, 1] + (list(range(4, 8)) if resize == 1 else []) + [12],
            1: [0, 1, 4, 5, 8, 11, 12],
            2: [0, 1, 6, 7, 9, 10, 12],
            3: [0, 1] + ([2] if resize == 2 else []) + list(range(3, 13)),
        }
        return [layout_keys[i] for i in indices[kind]]

    def check_layout(report, kind, resize):
        expected = layout_expected(kind, resize)
        assert_order(report, 2, expected)
        assert_hidden(report, 2, set(layout_keys) - set(expected))
        padding = [key for key in expected if 'padding' in key]
        if padding:
            assert report['controls']['2:layout-padding'][1] < report['controls'][f'2:/{padding[0]}:label'][1]
        else:
            assert '2:layout-padding' not in report['controls']
        for key in padding:
            assert report['propertyLabels'][f'2:/{key}:label'] == key.removeprefix('_N$padding')

    for kind in range(4):
        for resize in range(3):
            report = case(f'layout_{kind}_{resize}', 'cc.Layout', layout_expected(kind, resize),
                          {**layout_values, '_N$layoutType': kind, '_resize': resize})
            check_layout(report, kind, resize)
    for scale in (1.5, 2):
        report = case(f'layout_grid_dpi_{scale}', 'cc.Layout', layout_expected(3, 2),
                      {**layout_values, '_N$layoutType': 3, '_resize': 2}, scale=scale,
                      actions=gui.click(2, '1:section'))
        check_layout(report, 3, 2)

    # Use the actual dropdown controls and verify every mode transition preserves
    # all hidden values. No source file is saved during the transitions.
    preserved = copy.deepcopy(catalog['cc.Layout'])
    preserved.update({'__type__': 'cc.Layout', 'node': gui.ref(1), **layout_values,
                      '_N$layoutType': 0, '_resize': 0})
    preserved_data = [{'__type__': 'cc.Prefab', 'data': gui.ref(1)},
                      gui.node('LayoutRoot', components=(2,)), preserved]
    actions = []
    kind, resize = 0, 0
    transitions = [('_N$layoutType', 'HORIZONTAL', 1), ('_N$layoutType', 'VERTICAL', 2),
                   ('_N$layoutType', 'GRID', 3), ('_resize', 'CHILDREN', 2),
                   ('_resize', 'CONTAINER', 1), ('_N$layoutType', 'NONE', 0)]
    for index, (key, option, value) in enumerate(transitions):
        frame = 3 + index * 8
        actions += gui.click(frame, f'2:/{key}') + gui.click(frame + 3, f'2:/{key}:option:{option}')
        if key == '_resize':
            resize = value
        else:
            kind = value
        report, before, after = gui.run(args.exe, f'layout_switch_{index}', actions=actions,
                                       data=preserved_data, frames=frame + 8)
        expected = copy.deepcopy(preserved_data)
        expected[2].update({'_N$layoutType': kind, '_resize': resize})
        assert report['document'] == expected and before == after
        assert report['dirty'] and report['canUndo']
        check_layout(report, kind, resize)
    final_frame = 3 + len(transitions) * 8
    undone, before, after = gui.run(args.exe, 'layout_switch_undo', data=preserved_data,
                                   actions=actions + [{'frame': final_frame, 'op': 'undo'}], frames=final_frame + 6)
    check_layout(undone, 3, 1)
    assert undone['document'][2] == {**preserved, '_N$layoutType': 3, '_resize': 1} and before == after
    redone, before, after = gui.run(args.exe, 'layout_switch_redo', data=preserved_data,
                                   actions=actions + [{'frame': final_frame, 'op': 'undo'},
                                                      {'frame': final_frame + 3, 'op': 'redo'}], frames=final_frame + 9)
    check_layout(redone, 0, 1)
    assert redone['document'][2] == {**preserved, '_resize': 1} and before == after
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
