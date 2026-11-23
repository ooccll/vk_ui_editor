"""Check which component rows Creator 2.4.9 displays."""
import argparse
import copy
import json
from pathlib import Path
import re

import gui_inspector_edit as gui

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, default=ROOT / 'gui_imgui/build/vk_ui_editor_debug.exe')
    args = parser.parse_args()
    gui.OUT = ROOT / 'tests/out/inspector_ui_visibility'
    gui.PROJECT = gui.OUT / 'project'
    gui.PREFABS = gui.PROJECT / 'assets/Prefab'
    gui.PREFABS.mkdir(parents=True, exist_ok=True)
    schema = (ROOT / 'gui_imgui/inspector_schema_data.h').read_text(encoding='utf-8')
    catalog = {entry['type']: entry['defaults'] for entry in
               json.loads(re.search(r'R"COMPS\((.*)\)COMPS"', schema).group(1))}

    def fixture(type_, **values):
        comp = {**copy.deepcopy(catalog[type_]), '__type__': type_, 'node': gui.ref(1), **values}
        return [{'__type__': 'cc.Prefab', 'data': gui.ref(1)}, gui.node('Inspector', components=(2,)), comp]

    def check(name, data, shown, hidden, actions=(), expected=None):
        last_action = max((action['frame'] for action in actions), default=0)
        result, before, after = gui.run(args.exe, name, data=data, actions=actions, frames=last_action + 10)
        assert before == after
        assert result['document'] == (data if expected is None else expected)
        assert result['dirty'] == (expected is not None and expected != data)
        for key in shown:
            assert f'2:/{key}:label' in result['controls'], (name, 'missing', key)
        for key in hidden:
            assert f'2:/{key}:label' not in result['controls'], (name, 'unexpected', key)

    camera_3d_fields = ['_renderStages', '_nearClip', '_farClip', '_ortho']
    projection_fields = ['_fov', '_orthoSize']
    camera = fixture('cc.Camera', _fov=54, _orthoSize=20, _nearClip=2, _farClip=1000)
    del camera[1]['_is3DNode']
    del camera[2]['_ortho'], camera[2]['_alignWithScreen']
    check('camera_2d_default', camera, ['_alignWithScreen'], camera_3d_fields + projection_fields)
    camera[2]['alignWithScreen'] = False
    check('camera_2d_unaligned', camera, ['_orthoSize'], camera_3d_fields + ['_fov'])

    camera[1]['_is3DNode'] = True
    camera[2]['_node'] = camera[2].pop('node')
    check('camera_3d_ortho', camera, camera_3d_fields + ['_orthoSize'], ['_fov'])
    change_projection = gui.click(2, '1:section') + gui.click(6, '2:/_ortho')
    perspective = copy.deepcopy(camera)
    perspective[2]['_ortho'] = False
    check('camera_3d_perspective', camera, camera_3d_fields + ['_fov'], ['_orthoSize'],
          change_projection, perspective)
    aligned = copy.deepcopy(perspective)
    aligned[2]['alignWithScreen'] = True
    check('camera_3d_aligned', camera, camera_3d_fields, projection_fields,
          change_projection + gui.click(10, '2:/alignWithScreen'), aligned)

    video = fixture('cc.VideoPlayer', _remoteURL='https://example.invalid/intro.mp4',
                    _clip={'__uuid__': '40000000-0000-4000-8000-000000000010'})
    del video[2]['_resourceType']
    check('video_remote_default', video, ['_resourceType', '_remoteURL'], ['_clip'])
    video[2]['resourceType'] = 0
    change_source = gui.click(2, '1:section') + gui.click(6, '2:/resourceType') + gui.click(9, '2:/resourceType:option:LOCAL')
    local = copy.deepcopy(video)
    local[2]['resourceType'] = 1
    check('video_switch_to_local', video, ['_clip'], ['_remoteURL'], change_source, local)
    check('video_undo_to_remote', video, ['_remoteURL'], ['_clip'], change_source + [{'frame': 14, 'op': 'undo'}])

    sprites = ['clickeSpriteFrame', 'hoverSpriteFrame', 'diableSpriteFrame']
    colors = ['_labelTextColor_normal', '_labelTextColor_click', '_labelTextColor_hover', '_labelTextColor_disable']
    button = fixture('cc.ButtonExt', clickeSpriteFrame={'__uuid__': gui.SPRITE_UUID})
    del button[2]['spriteTransTarget'], button[2]['labelTransTarget']
    check('button_ext_unbound', button, ['spriteTransTarget', 'labelTransTarget'], sprites + colors)
    button[2]['_spriteTransTarget'] = None
    bind_sprite = {'frame': 4, 'op': 'set', 'id': 2, 'path': '/_spriteTransTarget', 'value': gui.ref(1)}
    sprite_bound = copy.deepcopy(button)
    sprite_bound[2]['_spriteTransTarget'] = gui.ref(1)
    check('button_ext_sprite_bound', button, sprites, colors, [bind_sprite], sprite_bound)
    bind_label = {'frame': 8, 'op': 'set', 'id': 2, 'path': '/labelTransTarget', 'value': gui.ref(1)}
    unbind_sprite = {**bind_sprite, 'frame': 12, 'value': None}
    label_bound = copy.deepcopy(button)
    label_bound[2]['labelTransTarget'] = gui.ref(1)
    check('button_ext_label_bound', button, colors, sprites, [bind_sprite, bind_label, unbind_sprite], label_bound)

    scroll_bars = {'_N$horizontalScrollBar': None, '_N$verticalScrollBar': None}
    scroll = fixture('cc.ScrollView', **scroll_bars, inertia=False, elastic=False)
    check('scrollview_generic', scroll,
          ['bounceDuration', 'showScrollBar', 'barMarginFromBoundary', 'barMarginForLength', 'scrollEvents'],
          ['brake', *scroll_bars])
    page = fixture('cc.PageView', **scroll_bars, inertia=False, elastic=False)
    check('pageview_custom', page, ['brake', 'bounceDuration', 'pageEvents', 'cancelInnerEvents'],
          ['horizontal', 'vertical', 'showScrollBar', 'barMarginFromBoundary', 'barMarginForLength',
           'scrollEvents', 'bounceWhenNeeded', 'whiteSwallowTouches', *scroll_bars])
    check('scrollbar_generic', fixture('cc.Scrollbar', enableAutoHide=False),
          ['_N$handle', 'enableAutoHide', 'autoHideTime'], ['_scrollView', '_touching', '_opacity'])
    check('page_indicator_generic', fixture('cc.PageViewIndicator'),
          ['spriteFrame', 'direction', 'cellSize', 'spacing'], ['_layout', '_pageView', '_indicators'])

    check('toggle_custom', fixture('cc.Toggle'), ['_N$isChecked', 'checkMark', 'checkEvents'], ['clickEvents'])
    check('toggle_object_generic', fixture('cc.ToggleObject'), ['activateList', 'deactivateList'], ['_toggle'])
    editbox = fixture('cc.EditBox', **{'_N$fontSize': 29, '_N$backgroundImage': None})
    check('editbox_custom', editbox, ['_string', '_N$textLabel', '_N$placeholderLabel', '_N$background'],
          ['backgroundImage', '_N$backgroundImage', 'fontSize', '_N$fontSize', 'lineHeight', 'fontColor',
           'placeholderFontSize', 'placeholderFontColor', '_N$stayOnTop'])

    for type_ in ('cc.Animation', 'cc.SkeletonAnimation'):
        animation = fixture(type_, _currentClip=None, _writableClips=[])
        check(type_.removeprefix('cc.') + '_generic', animation,
              ['_defaultClip', '_clips', 'playOnLoad', 'playOnLoadDelay', 'playOnLoadDelayRandomMin',
               'playOnLoadDelayRandomMax', 'playOnVisible', 'playOnVisibleDelay', 'playOnVisibleDelayRandomMin',
               'playOnVisibleDelayRandomMax'], ['_currentClip', '_writableClips'])
    print('PASS Creator component field visibility and value retention')


if __name__ == '__main__':
    main()
