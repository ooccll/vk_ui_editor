"""Check LabelExt's virtual writing controls and their Label backing data."""
import argparse
import json
from pathlib import Path

import gui_inspector_edit as gui


LABEL = 2
LABEL_EXT = 3
WRITING_MODE = f'{LABEL_EXT}:/writingMode'
LABEL_OVERFLOW = f'{LABEL}:/_N$overflow'
VERTICAL_OVERFLOW = f'{LABEL_EXT}:/verticalOverflow'
VERTICAL_CONTROLS = ('columnDirection', 'verticalCharacterSpacing', 'verticalColumnSpacing', 'verticalOverflow')


def fixture(vertical=False):
    label = gui.label(1, 'LabelExt')
    label['_N$overflow'] = 5 if vertical else 3
    if vertical:
        label.update(_writingMode=1, _verticalColumnSpacing=4)
    ext = {'__type__': 'cc.LabelExt', 'node': gui.ref(1), '_enabled': True}
    return [{'__type__': 'cc.Prefab', 'data': gui.ref(1)},
            gui.node('LabelExt', components=(LABEL_EXT, LABEL)), label, ext]


def press(frame, key):
    return [{'frame': frame, 'op': 'key', 'key': key, 'down': True},
            {'frame': frame + 1, 'op': 'key', 'key': key, 'down': False}]


def assert_vertical_controls(result, expected):
    for name in VERTICAL_CONTROLS:
        assert (f'{LABEL_EXT}:/{name}:label' in result['controls']) == expected, name


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, default=gui.ROOT / 'gui_imgui/build/vk_ui_editor_debug.exe')
    args = parser.parse_args()
    gui.OUT = gui.ROOT / 'tests/out/gui_inspector_label_ext'
    gui.PROJECT = gui.OUT / 'project'
    gui.PREFABS = gui.PROJECT / 'assets/Prefab'
    gui.PREFABS.mkdir(parents=True, exist_ok=True)

    switch_vertical = gui.click(5, WRITING_MODE) + gui.click(10, WRITING_MODE + ':option:VERTICAL')

    data = fixture()
    data[LABEL]['_N$overflow'] = 5
    horizontal, before, after = gui.run(args.exe, 'horizontal', data=data)
    assert horizontal['propertyLabels'][WRITING_MODE + ':value'] == 'HORIZONTAL'
    assert horizontal['propertyLabels'][LABEL_OVERFLOW + ':value'] == 'RESIZE_HEIGHT'
    assert f'{LABEL}:/_enableWrapText:label' not in horizontal['controls']
    assert_vertical_controls(horizontal, False)
    assert not horizontal['dirty'] and horizontal['document'] == data and before == after

    data = fixture()
    data[LABEL].update(overflow=3, _overflow=3)
    vertical, before, after = gui.run(args.exe, 'vertical', switch_vertical, data=data)
    assert_vertical_controls(vertical, True)
    assert vertical['propertyLabels'][WRITING_MODE + ':value'] == 'VERTICAL'
    assert vertical['propertyLabels'][VERTICAL_OVERFLOW + ':value'] == 'RESIZE_WIDTH'
    assert vertical['propertyLabels'][LABEL_OVERFLOW + ':value'] == 'RESIZE_WIDTH'
    assert vertical['document'][LABEL]['_writingMode'] == 1
    assert all(vertical['document'][LABEL][k] == 5 for k in ('_N$overflow', '_overflow', 'overflow'))
    assert vertical['document'][LABEL_EXT] == data[LABEL_EXT]
    assert vertical['dirty'] and vertical['canUndo'] and before == after

    undo, before, after = gui.run(args.exe, 'undo', switch_vertical + press(15, 'ctrl+z'), data=data)
    assert_vertical_controls(undo, False)
    assert not undo['dirty'] and undo['canRedo'] and undo['document'] == data and before == after

    data = fixture(vertical=True)
    data[LABEL].update({'_N$overflow': 3, 'overflow': 3})
    legacy, before, after = gui.run(args.exe, 'vertical_legacy_overflow', data=data)
    assert legacy['propertyLabels'][VERTICAL_OVERFLOW + ':value'] == 'RESIZE_WIDTH'
    assert legacy['propertyLabels'][LABEL_OVERFLOW + ':value'] == 'RESIZE_WIDTH'
    assert f'{LABEL}:/_enableWrapText:label' in legacy['controls']
    assert not legacy['dirty'] and legacy['document'] == data and before == after

    write_overflow = [{'frame': 5, 'op': 'set', 'id': LABEL, 'path': '/_N$overflow', 'value': 3}]
    edited, _, _ = gui.run(args.exe, 'vertical_overflow_edit', write_overflow, data=data)
    assert edited['dirty'] and edited['canUndo']
    assert edited['document'][LABEL]['_N$overflow'] == edited['document'][LABEL]['overflow'] == 5

    data = fixture(vertical=True)
    data[LABEL_EXT].update(writingMode=0, _verticalColumnSpacing=99, verticalOverflow=2)
    data[LABEL_EXT]['_N$verticalOverflow'] = 0
    column_direction = f'{LABEL_EXT}:/columnDirection'
    edits = (gui.click(5, column_direction)
             + gui.click(10, column_direction + ':option:LEFT_TO_RIGHT')
             + gui.text_edit(14, f'{LABEL_EXT}:/verticalCharacterSpacing', '4.5')
             + gui.text_edit(23, f'{LABEL_EXT}:/verticalColumnSpacing', '-2')
             + gui.click(32, VERTICAL_OVERFLOW) + gui.click(37, VERTICAL_OVERFLOW + ':option:CLAMP'))
    result, _, after = gui.run(args.exe, 'saved', edits + gui.click(42, 'save'), data=data, frames=47)
    saved = json.loads(after)
    assert not result['dirty'] and saved[LABEL_EXT] == data[LABEL_EXT]
    assert result['propertyLabels'][WRITING_MODE + ':value'] == 'VERTICAL'
    assert result['propertyLabels'][VERTICAL_OVERFLOW + ':value'] == 'CLAMP'
    assert f'{LABEL_EXT}:/_verticalColumnSpacing:label' not in result['controls']
    assert f'{LABEL_EXT}:/_N$verticalOverflow:label' not in result['controls']
    assert saved[LABEL]['_columnDirection'] == 1 and saved[LABEL]['_N$overflow'] == 1
    assert saved[LABEL]['_verticalCharacterSpacing'] == 4.5 and saved[LABEL]['_verticalColumnSpacing'] == 0

    orphan = [data[0], gui.node('LabelExt only', components=(LABEL,)), data[LABEL_EXT]]
    missing, before, after = gui.run(args.exe, 'missing_label', gui.click(5, f'{LABEL}:/writingMode'), data=orphan)
    assert missing['propertyLabels'][f'{LABEL}:/writingMode:value'] == 'HORIZONTAL'
    assert f'{LABEL}:/writingMode:option:VERTICAL' not in missing['controls']
    assert not missing['dirty'] and missing['document'] == orphan and before == after


if __name__ == '__main__':
    main()
