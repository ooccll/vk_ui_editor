"""Check LabelExt's controls, Label data and rendered writing direction."""
import argparse
import json
import os
from pathlib import Path
import shutil

from PIL import Image, ImageChops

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


def ink_runs(mask, axis):
    result = []
    start = 0
    inside = False
    for index, filled in enumerate([*mask.getprojection()[axis], 0]):
        if filled and not inside:
            start = index
        if not filled and inside:
            result.append((start, index))
        inside = bool(filled)
    return result


def read_ink(path):
    with Image.open(path) as pixels:
        red, green, blue, alpha = pixels.convert('RGBA').split()

    def strong(channel):
        return channel.point(lambda value: 255 if value >= 160 else 0)

    opaque = strong(alpha)
    white = ImageChops.darker(ImageChops.darker(strong(blue), strong(green)), opaque)
    sibling = ImageChops.darker(ImageChops.darker(strong(red), ImageChops.invert(strong(green))), opaque)
    assert white.getbbox() and sibling.getbbox(), path
    return white, sibling


def check_preview(exe):
    font_uuid = '60000000-0000-4000-8000-000000000001'
    fonts = gui.PROJECT / 'assets/Fonts'
    fonts.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(Path(os.environ.get('WINDIR', 'C:/Windows')) / 'Fonts/arial.ttf', fonts / 'Vertical.ttf')
    (fonts / 'Vertical.ttf.meta').write_text(json.dumps({'uuid': font_uuid, 'importer': 'ttf-font'}), encoding='utf-8')

    def capture(frame, name):
        return {'frame': frame, 'op': 'preview-save', 'path': str(gui.OUT / (name + '_pixels.png'))}

    def checkpoint(frame):
        return {'frame': frame, 'op': 'preview-checkpoint'}

    def setup(use_system_font, text):
        data = fixture()
        data[LABEL].update(_string=text, _fontSize=40, _lineHeight=48, _writingMode=0,
                           _isSystemFontUsed=use_system_font)
        data[LABEL].update({'_N$string': text, '_N$overflow': 0})
        if not use_system_font:
            data[LABEL]['_N$file'] = {'__uuid__': font_uuid}
        sibling = gui.node('Other Label', parent=1, components=(5,))
        sibling['_trs']['array'][0] = 350
        sibling['_color'] = {'__type__': 'cc.Color', 'r': 255, 'g': 0, 'b': 0, 'a': 255}
        data[1]['_children'] = [gui.ref(4)]
        return data + [sibling, gui.label(4, 'Other Label')]

    switch_vertical = gui.click(5, WRITING_MODE) + gui.click(10, WRITING_MODE + ':option:VERTICAL')
    switch_horizontal = gui.click(20, WRITING_MODE) + gui.click(25, WRITING_MODE + ':option:HORIZONTAL')

    for backend, use_system_font in [('cpu', True), ('gpu', True), ('gpu', False)]:
        name = f'writing_preview_{backend}_' + ('system' if use_system_font else 'ttf')
        options = ('--preview-renderer', backend, '--preview-text-backend', 'native',
                   '--preview-state', '{"show_background":false}')
        data = setup(use_system_font, 'LLLL')
        actions = ([capture(3, name + '_before'), checkpoint(4)] + switch_vertical
                   + [capture(16, name + '_vertical'), checkpoint(17)] + switch_horizontal
                   + [capture(31, name + '_restored'), checkpoint(32)])
        report, before, after = gui.run(exe, name, actions, data=data, frames=34, extra=options)
        horizontal, other = read_ink(gui.OUT / (name + '_before_pixels.png'))
        vertical, other_vertical = read_ink(gui.OUT / (name + '_vertical_pixels.png'))
        restored, other_restored = read_ink(gui.OUT / (name + '_restored_pixels.png'))
        horizontal_chars, vertical_chars = ink_runs(horizontal, 0), ink_runs(vertical, 1)
        assert len(horizontal_chars) == len(vertical_chars) == 4, (name, horizontal_chars, vertical_chars)
        horizontal_rows, vertical_cols = ink_runs(horizontal, 1), ink_runs(vertical, 0)
        assert len(horizontal_rows) == len(vertical_cols) == 1, (name, horizontal_rows, vertical_cols)
        # Cocos renders upright glyphs. Each glyph retains its width and height when stacked.
        h_width = horizontal_chars[0][1] - horizontal_chars[0][0]
        v_width = vertical_cols[0][1] - vertical_cols[0][0]
        h_height = horizontal_rows[0][1] - horizontal_rows[0][0]
        v_height = vertical_chars[0][1] - vertical_chars[0][0]
        assert abs(h_width - v_width) <= 2 and abs(h_height - v_height) <= 2, (name, h_width, v_width, h_height, v_height)
        assert restored.tobytes() == horizontal.tobytes(), name
        assert other.tobytes() == other_vertical.tobytes() == other_restored.tobytes(), name
        checkpoints = [event for event in report['events'] if event['op'] == 'preview-checkpoint']
        assert all(event['renderer'] == backend for event in checkpoints)
        original_hash, vertical_hash, restored_hash = [event['imageHash'] for event in checkpoints]
        assert original_hash != vertical_hash and restored_hash == original_hash, name
        assert report['document'] == data and not report['dirty'] and before == after

    name = 'vertical_columns_preview'
    options = ('--preview-renderer', 'gpu', '--preview-text-backend', 'native',
               '--preview-state', '{"show_background":false}')
    data = setup(True, 'LLLI\nLL')
    data[LABEL]['_enableWrapText'] = False
    direction = f'{LABEL_EXT}:/columnDirection'
    spacing = f'{LABEL_EXT}:/verticalCharacterSpacing'
    column_spacing = f'{LABEL_EXT}:/verticalColumnSpacing'
    actions = (switch_vertical + [capture(16, name + '_rtl')] + gui.click(20, direction)
               + gui.click(25, direction + ':option:LEFT_TO_RIGHT') + [capture(31, name + '_ltr')]
               + gui.text_edit(35, spacing, '12') + [capture(47, name + '_spaced')]
               + gui.text_edit(51, column_spacing, '10') + [capture(63, name + '_separated')]
               + gui.click(67, VERTICAL_OVERFLOW) + gui.click(72, VERTICAL_OVERFLOW + ':option:RESIZE_WIDTH')
               + [capture(78, name + '_wrapped')])
    report, before, after = gui.run(exe, name, actions, data=data, frames=81, extra=options)

    def columns(suffix):
        mask, _ = read_ink(gui.OUT / (name + suffix + '_pixels.png'))
        x_runs = ink_runs(mask, 0)
        y_runs = [ink_runs(mask.crop((left, 0, right, mask.height)), 1) for left, right in x_runs]
        return mask, x_runs, y_runs

    _, _, rtl = columns('_rtl')
    mask, x_runs, ltr = columns('_ltr')
    _, x_spaced, spaced = columns('_spaced')
    _, x_separated, separated = columns('_separated')
    _, _, wrapped = columns('_wrapped')
    assert list(map(len, rtl)) == [2, 4] and list(map(len, ltr)) == list(map(len, spaced)) == [4, 2]
    assert separated == spaced
    left, right = x_runs[0]
    top, bottom = ltr[0][-1]
    i_box = mask.crop((left, top, right, bottom)).getbbox()
    assert i_box[2] - i_box[0] < (right - left) / 2, i_box
    old_advance, new_advance = ltr[0][1][0] - ltr[0][0][0], spaced[0][1][0] - spaced[0][0][0]
    assert old_advance == 40 and new_advance == 52, (old_advance, new_advance)
    old_gap, new_gap = x_spaced[1][0] - x_spaced[0][1], x_separated[1][0] - x_separated[0][1]
    assert new_gap == old_gap + 10, (old_gap, new_gap)
    # RESIZE_WIDTH wraps even with Enable Wrap Text off. Four 40px characters
    # with 12px gaps need 196px, so the 180px control splits before the final I.
    assert list(map(len, wrapped)) == [3, 1, 2], wrapped
    label = report['document'][LABEL]
    assert label['_verticalCharacterSpacing'] == 12 and label['_verticalColumnSpacing'] == 10
    assert label['_N$overflow'] == 5 and before == after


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
    check_preview(args.exe)


if __name__ == '__main__':
    main()
