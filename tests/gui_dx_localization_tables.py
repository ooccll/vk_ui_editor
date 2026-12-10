"""Exercise DX string-table usage, source editing, and prefab binding via ImGui."""
import argparse
import json
from pathlib import Path
from tempfile import TemporaryDirectory

import gui_inspector_edit as ui
from gui_dx_button import act
from gui_dx_label import setup
from gui_list_view import hover_click


PRIMARY = "Scheme/Case/string_ui.txt"
TIPS = "Scheme/Case/string_tips.txt"
EXTRA = "Scheme/Case/string_zz_extra.txt"
SHARED = "SharedText"
TOGGLE = "ToggleTip"
EXTRA_ID = "ExtraCaption"
ADDED = "AddedCaption"
ORIGINAL = "旧版正文"
UPDATED = "替换后的正文"
NEW_LINES = ("新增文案", "第二行")
HEADER = "ID\tLength\tString"
BOM = b"\xef\xbb\xbf"
ENTRY = "dx-string-tables"
PREFIX = "dx-strings-"


def fixture():
    def localization(owner, table, key, enabled=True):
        return {"__type__": "cc.Localization", "node": ui.ref(owner), "_enabled": enabled,
                "tablePath": table, "key": key}

    def tips(owner, kind, table, key):
        return {"__type__": "cc." + kind, "node": ui.ref(owner), "_enabled": True,
                "buttonTipsEnabled": True, "buttonTipsTable": table, "buttonTipsKey": key}

    return [
        {"__type__": "cc.Prefab", "data": ui.ref(1)},
        ui.node("Caption", components=(2, 3), children=(4, 7, 9, 11)),
        ui.label(1, "Fixture"), localization(1, PRIMARY, SHARED),
        ui.node("Rich", parent=1, components=(5, 6)),
        {"__type__": "cc.RichText", "node": ui.ref(4), "_enabled": True,
         "_N$string": "Fixture", "_N$fontSize": 20, "_N$lineHeight": 24, "_N$maxWidth": 0},
        localization(4, PRIMARY, SHARED),
        ui.node("Button", parent=1, components=(8,)), tips(7, "Button", PRIMARY, SHARED),
        ui.node("Toggle", parent=1, components=(10,)), tips(9, "Toggle", TIPS, TOGGLE),
        ui.node("DisabledBinding", parent=1, components=(12, 13)),
        ui.label(11, "Fixture"), localization(11, PRIMARY, SHARED, enabled=False),
    ]


def encoded_row(key, raw, encoding, newline):
    return f"{key}\t{len(raw.encode(encoding))}\t{raw}{newline}".encode(encoding)


def source_tables(product):
    primary = product / PRIMARY
    primary.write_bytes((HEADER + "\r\n" + f"{SHARED}\t0\t{ORIGINAL}\r\n" +
                         "Keep\t0\t原样保留\\n示例\r\n").encode("gb18030"))
    tips = product / TIPS
    tips.write_bytes(BOM + (HEADER + "\n" + f"{TOGGLE}\t0\t切换提示\n").encode("utf-8"))
    return primary, tips


def run(exe, name, actions, data=None):
    return ui.run(exe, name, actions, data=fixture() if data is None else data,
                  frames=max((a["frame"] for a in actions), default=4) + 9,
                  extra=("--preview-renderer", "cpu", "--preview-text-backend", "native"))


def open_panel():
    return hover_click(4, "menu-tools") + hover_click(10, ENTRY)


def close_table_filter(frame):
    return [act(frame, "key", key="escape", down=True), act(frame + 1, "key", key="escape", down=False)]


def pick_table(start, table):
    actions = hover_click(start, PREFIX + "table") + hover_click(start + 6, PREFIX + "table:" + table)
    return actions + close_table_filter(start + 8)


def entry(table, key):
    return f"{PREFIX}row:{table}:{key}"


def assert_no_prefab_edit(report, before, after, data=None):
    assert not report["dirty"] and not report["error"] and before == after
    assert report["document"] == (fixture() if data is None else data)


def test_usage(exe):
    actions = open_panel() + hover_click(16, PREFIX + "used")
    report, before, after = run(exe, "dx_strings_used", actions)
    assert_no_prefab_edit(report, before, after)
    shared = f"{PREFIX}used:{PRIMARY}:{SHARED}:4"
    toggle = f"{PREFIX}used:{TIPS}:{TOGGLE}:1"
    assert {key for key in report["controls"] if key.startswith(PREFIX + "used:")} == {shared, toggle}

    actions += ui.text_edit(22, PREFIX + "search", TOGGLE, enter=False)
    filtered, before, after = run(exe, "dx_strings_used_key_filter", actions)
    assert_no_prefab_edit(filtered, before, after)
    assert {key for key in filtered["controls"] if key.startswith(PREFIX + "used:")} == {toggle}


def test_table_filter(exe, product):
    (product / EXTRA).write_text(HEADER + "\n" + f"{EXTRA_ID}\t0\t扩展词条\n", encoding="utf-8")
    primary_row = f"{PREFIX}row:{PRIMARY}:{SHARED}"
    keep_row = f"{PREFIX}row:{PRIMARY}:Keep"
    tips_row = f"{PREFIX}row:{TIPS}:{TOGGLE}"
    extra_row = f"{PREFIX}row:{EXTRA}:{EXTRA_ID}"
    actions = open_panel() + [act(14, "wait", ms=100), act(17, "layout-checkpoint")]
    actions += hover_click(21, PREFIX + "table")
    actions += ui.text_edit(27, PREFIX + "table-search", "STRING_UI", enter=False)
    actions += [act(34, "layout-checkpoint")]
    actions += hover_click(38, PREFIX + "table:" + PRIMARY)
    actions += [act(43, "layout-checkpoint")]
    actions += ui.text_edit(47, PREFIX + "table-search", "string_", enter=False)
    actions += hover_click(57, PREFIX + "table:" + TIPS)
    actions += [act(62, "layout-checkpoint")]
    actions += hover_click(66, PREFIX + "table:all") + close_table_filter(70)
    report, before, after = run(exe, "dx_strings_table_filter", actions)
    assert_no_prefab_edit(report, before, after)
    checkpoints = [event["controls"] for event in report["events"] if event["op"] == "layout-checkpoint"]
    def rows(controls):
        return {key for key in controls if key.startswith(PREFIX + "row:Scheme/Case/")}

    assert rows(checkpoints[0]) == {primary_row, keep_row, tips_row, extra_row}
    search_results = {key for key in checkpoints[1] if key.startswith(PREFIX + "table:Scheme/Case/")}
    assert search_results == {PREFIX + "table:" + PRIMARY}
    assert rows(checkpoints[2]) == {primary_row, keep_row}
    assert rows(checkpoints[3]) == {primary_row, keep_row, tips_row}
    assert rows(report["controls"]) == {primary_row, keep_row, tips_row, extra_row}

    data = fixture()
    data[13]["tablePath"] = "Scheme/Case/string_disabled.txt"
    field = "3:/key"
    actions = [act(3, "scroll", y=1500)] + hover_click(8, field + ":choose")
    actions += [act(13, "wait", ms=100), act(17, "layout-checkpoint")]
    actions += hover_click(21, extra_row) + hover_click(27, PREFIX + "bind")
    actions += hover_click(34, field + ":choose") + [act(39, "layout-checkpoint")]
    actions += hover_click(43, PREFIX + "close") + hover_click(49, field + ":clear")
    actions += hover_click(56, field + ":choose") + [act(61, "layout-checkpoint")]
    report, _, _ = run(exe, "dx_strings_table_usage_count", actions, data=data)
    usage_keys = [{key for key in event["controls"] if key.startswith(PREFIX + "usage:")}
                  for event in report["events"] if event["op"] == "layout-checkpoint"]
    assert usage_keys == [{PREFIX + "usage:3/5"}, {PREFIX + "usage:4/5"}, {PREFIX + "usage:3/5"}]
    assert report["document"][3] == {**data[3], "tablePath": "", "key": ""}


def test_inspector_binding(exe):
    field = "3:/key"
    scroll = [act(3, "scroll", y=1500)]
    actions = scroll + ui.copy_text(8, field) + ui.text_edit(20, field, "Keep") + [act(29, "save")]
    edited, _, after = run(exe, "dx_strings_inspector_edit", actions)
    saved = json.loads(after)
    assert edited["propertyLabels"][field + ":label"] == "字符串ID"
    assert edited["clipboard"] == SHARED
    assert not edited["dirty"] and not edited["error"]
    assert saved[3] == {**fixture()[3], "key": "Keep"}

    actions = scroll + hover_click(8, field + ":choose") + [act(12, "wait", ms=100)]
    actions += ui.text_edit(16, PREFIX + "search-id", "Shared", enter=False)
    actions += [act(23, "layout-checkpoint")]
    actions += ui.text_edit(26, PREFIX + "search-content", "切换提示", enter=False)
    actions += [act(33, "layout-checkpoint")]
    actions += ui.text_edit(36, PREFIX + "search-id", "Toggle", enter=False)
    actions += hover_click(44, PREFIX + "row:" + TOGGLE) + hover_click(50, PREFIX + "bind")
    actions += [act(57, "save")]
    bound, _, after = run(exe, "dx_strings_inspector_pick_other_table", actions, data=saved)
    matches = [{key for key in event["controls"] if key.startswith(PREFIX + "row:Scheme/Case/")}
               for event in bound["events"] if event["op"] == "layout-checkpoint"]
    assert matches == [{f"{PREFIX}row:{PRIMARY}:{SHARED}"}, set()]
    saved = json.loads(after)
    assert not bound["dirty"] and not bound["error"]
    assert saved[3] == {**fixture()[3], "tablePath": TIPS, "key": TOGGLE}
    assert saved[2] == fixture()[2] and saved[6] == fixture()[6]

    actions = scroll + hover_click(8, field + ":clear") + [act(16, "save")]
    cleared, _, after = run(exe, "dx_strings_inspector_clear", actions, data=saved)
    saved = json.loads(after)
    assert not cleared["dirty"] and not cleared["error"]
    assert saved[3] == {**fixture()[3], "tablePath": "", "key": ""}

    actions = scroll + ui.text_edit(8, field, "UnknownStringId")
    invalid, before, after = run(exe, "dx_strings_inspector_unknown_id", actions, data=saved)
    assert invalid["error"] and not invalid["dirty"] and before == after
    assert invalid["document"] == saved

    row = f"{PREFIX}row:{TIPS}:{TOGGLE}"
    actions += hover_click(18, field + ":choose") + [act(23, "wait", ms=100)]
    actions += hover_click(28, row)
    actions += [act(31, "click", target=row), act(32, "release", target=field), act(37, "save")]
    rebound, _, after = run(exe, "dx_strings_inspector_double_click", actions, data=saved)
    assert not rebound["dirty"] and not rebound["error"]
    assert json.loads(after)[3] == {**fixture()[3], "tablePath": TIPS, "key": TOGGLE}


def test_refresh(exe, primary):
    replacement = "ReloadedStringId"
    actions = open_panel() + [act(14, "wait", ms=100), act(17, "layout-checkpoint")]
    actions += [act(18, "external-write-text", path=str(primary),
                    text=f"{HEADER}\n{replacement}\t12\t更新后\n")]
    actions += hover_click(22, PREFIX + "refresh") + [act(28, "wait", ms=100)]
    report, before, after = run(exe, "dx_strings_refresh", actions)
    assert_no_prefab_edit(report, before, after)
    checkpoint = next(event["controls"] for event in report["events"] if event["op"] == "layout-checkpoint")
    assert f"{PREFIX}row:{PRIMARY}:{SHARED}" in checkpoint
    assert f"{PREFIX}row:{PRIMARY}:{SHARED}" not in report["controls"]
    assert f"{PREFIX}row:{PRIMARY}:{replacement}" in report["controls"]


def test_crud(exe, primary, tips):
    old_primary = primary.read_bytes()
    old_tips = tips.read_bytes()
    actions = open_panel() + pick_table(18, PRIMARY)
    actions += ui.text_edit(30, PREFIX + "search-id", SHARED, enter=False)
    actions += hover_click(39, PREFIX + "add") + ui.text_edit(46, PREFIX + "key", ADDED, enter=False)
    actions += ui.text_edit(54, PREFIX + "text", NEW_LINES[0], enter=False)
    actions += [act(61, "key", key="enter", down=True), act(62, "key", key="enter", down=False),
                act(64, "text", value=NEW_LINES[1])]
    actions += hover_click(70, PREFIX + "apply") + [act(76, "wait", ms=100), act(80, "layout-checkpoint")]
    actions += hover_click(85, PREFIX + "bind") + [act(92, "save")]
    added, _, after = run(exe, "dx_strings_add_gb18030_and_bind", actions)
    saved = json.loads(after)
    assert not added["dirty"] and not added["error"] and added["document"] == saved
    assert saved[3] == {**fixture()[3], "key": ADDED}
    assert saved[2] == fixture()[2]
    checkpoint = next(event for event in added["events"] if event["op"] == "layout-checkpoint")
    assert entry(PRIMARY, ADDED) in checkpoint["controls"]
    new_row = encoded_row(ADDED, "\\n".join(NEW_LINES), "gb18030", "\r\n")
    assert primary.read_bytes() == old_primary + new_row
    assert tips.read_bytes() == old_tips

    actions = open_panel() + [act(13, "wait", ms=100), act(16, "tree-checkpoint")]
    actions += ui.text_edit(20, PREFIX + "search-content", ORIGINAL, enter=False)
    actions += hover_click(28, entry(PRIMARY, SHARED)) + hover_click(35, PREFIX + "edit")
    actions += [act(39, "layout-checkpoint")]
    actions += ui.text_edit(43, PREFIX + "text", UPDATED, enter=False)
    actions += hover_click(54, PREFIX + "apply") + [act(62, "wait", ms=100), act(66, "tree-checkpoint")]
    edited, before, after = run(exe, "dx_strings_edit_refresh_preview", actions)
    assert_no_prefab_edit(edited, before, after)
    editing = next(event["controls"] for event in edited["events"] if event["op"] == "layout-checkpoint")
    assert PREFIX + "text" in editing and PREFIX + "key" not in editing
    assert entry(PRIMARY, SHARED) in edited["controls"]
    revised_primary = old_primary.replace(f"{SHARED}\t0\t{ORIGINAL}\r\n".encode("gb18030"),
                                         encoded_row(SHARED, UPDATED, "gb18030", "\r\n"))
    assert primary.read_bytes() == revised_primary + new_row
    old_frame, new_frame = [event for event in edited["events"] if event["op"] == "tree-checkpoint"]
    assert old_frame["renderedRevision"] == new_frame["renderedRevision"]
    assert old_frame["imageHash"] != new_frame["imageHash"]

    actions = open_panel() + [act(14, "wait", ms=100)]
    actions += hover_click(34, entry(TIPS, TOGGLE)) + hover_click(41, PREFIX + "edit")
    tip_replacement = "更新切换提示"
    actions += ui.text_edit(48, PREFIX + "text", tip_replacement, enter=False) + hover_click(59, PREFIX + "apply")
    unicode_edit, before, after = run(exe, "dx_strings_edit_utf8_bom", actions)
    assert_no_prefab_edit(unicode_edit, before, after)
    assert tips.read_bytes() == BOM + (HEADER + "\n").encode() + encoded_row(TOGGLE, tip_replacement, "utf-8", "\n")

    actions = open_panel() + [act(14, "wait", ms=100)] + hover_click(30, entry(PRIMARY, ADDED))
    actions += hover_click(38, PREFIX + "bind") + [act(46, "save")]
    unbound = fixture()
    unbound[1]["_components"] = [ui.ref(2)]
    unbound[3] = None
    result, _, after = run(exe, "dx_strings_bind_creates_component", actions, data=unbound)
    saved = json.loads(after)
    binding = saved[saved[1]["_components"][-1]["__id__"]]
    assert not result["dirty"] and binding["__type__"] == "cc.Localization" and binding["key"] == ADDED

    actions = open_panel() + [act(14, "wait", ms=100)]
    actions += hover_click(34, entry(PRIMARY, ADDED), button=1) + hover_click(41, PREFIX + "delete")
    actions += [act(48, "wait", ms=100)] + hover_click(51, PREFIX + "confirm-delete")
    deleted, before, after = run(exe, "dx_strings_delete_entry", actions)
    assert_no_prefab_edit(deleted, before, after)
    assert primary.read_bytes() == revised_primary
    assert entry(PRIMARY, ADDED) not in deleted["controls"]


def test_edit_dialog_width(exe):
    actions = open_panel() + [act(14, "wait", ms=100)]
    actions += hover_click(20, entry(PRIMARY, SHARED)) + hover_click(27, PREFIX + "edit")
    actions += [act(frame, "layout-checkpoint") for frame in (30, 54)]
    actions += hover_click(58, PREFIX + "cancel-edit") + hover_click(64, PREFIX + "add")
    actions += [act(frame, "layout-checkpoint") for frame in (67, 91)]
    report, before, after = run(exe, "dx_strings_edit_dialog_width", actions)
    assert_no_prefab_edit(report, before, after)
    widths = []
    for event in report["events"]:
        if event["op"] == "layout-checkpoint":
            left, _, right, _ = event["controls"][PREFIX + "text"]
            widths.append(right - left)
    assert len(widths) == 4 and widths[0] > 0 and len(set(widths)) == 1, widths


def test_dialog_close(exe, primary):
    original = primary.read_bytes()
    actions = open_panel() + [act(14, "wait", ms=100)]
    actions += hover_click(20, entry(PRIMARY, SHARED)) + hover_click(27, PREFIX + "edit")
    actions += ui.text_edit(34, PREFIX + "text", UPDATED, enter=False)
    actions += [act(41, "layout-checkpoint")]
    actions += hover_click(45, PREFIX + "edit-title-close") + [act(50, "layout-checkpoint")]
    actions += hover_click(54, PREFIX + "used") + [act(60, "layout-checkpoint")]
    actions += hover_click(65, PREFIX + "title-close") + [act(70, "layout-checkpoint")]
    report, before, after = run(exe, "dx_strings_close_with_title_button", actions)
    assert_no_prefab_edit(report, before, after)
    assert primary.read_bytes() == original
    edit, browse, used, closed = [event["controls"] for event in report["events"]
                                  if event["op"] == "layout-checkpoint"]
    assert PREFIX + "text" in edit and PREFIX + "text" not in browse
    assert entry(PRIMARY, SHARED) in browse and PREFIX + "search" in used
    assert PREFIX + "title-close" not in closed and PREFIX + "close" not in closed
    for controls, footer, title in ((edit, "cancel-edit", "edit-title-close"),
                                    (browse, "close", "title-close"),
                                    (used, "close", "title-close")):
        left, _, right, _ = controls[PREFIX + footer]
        title_right = controls[PREFIX + title][2]
        assert abs(right - title_right) < (right - left) * 0.5


def test_cancel_duplicate(exe, primary, tips):
    old_primary = primary.read_bytes()
    old_tips = tips.read_bytes()
    actions = open_panel() + [act(14, "wait", ms=100)]
    actions += ui.text_edit(20, PREFIX + "search-id", TOGGLE, enter=False)
    actions += hover_click(28, entry(TIPS, TOGGLE)) + hover_click(34, PREFIX + "add")
    actions += hover_click(40, PREFIX + "edit-table") + hover_click(46, PREFIX + "edit-table:" + TIPS)
    actions += ui.text_edit(52, PREFIX + "key", TOGGLE, enter=False)
    actions += ui.text_edit(60, PREFIX + "text", "重复 ID 的内容", enter=False)
    actions += hover_click(68, PREFIX + "apply") + [act(73, "layout-checkpoint")]
    actions += hover_click(78, PREFIX + "cancel-edit") + [act(82, "layout-checkpoint")]
    actions += hover_click(87, PREFIX + "bind") + [act(94, "save")]
    cancelled, _, after = run(exe, "dx_strings_cancel_duplicate", actions)
    assert not cancelled["dirty"] and not cancelled["error"]
    duplicate, restored = (event["controls"] for event in cancelled["events"] if event["op"] == "layout-checkpoint")
    assert PREFIX + "edit-key-error" in duplicate
    rows = {key for key in restored if key.startswith(PREFIX + "row:Scheme/Case/")}
    assert rows == {entry(TIPS, TOGGLE)}
    assert json.loads(after)[3] == {**fixture()[3], "tablePath": TIPS, "key": TOGGLE}
    assert primary.read_bytes() == old_primary and tips.read_bytes() == old_tips


def test_project_references(exe, primary):
    directory = ui.PROJECT / "assets" / "Prefab" / "Reference"
    directory.mkdir(parents=True)
    saved = fixture()
    saved[8]["buttonTipsEnabled"] = False
    saved[10]["buttonTipsTable"] = PRIMARY
    saved[10]["buttonTipsKey"] = SHARED
    external = directory / "Saved.prefab"
    contents = json.dumps(saved, ensure_ascii=False)
    external.write_text(contents, encoding="utf-8")
    original = primary.read_bytes()
    expected = {
        PREFIX + "reference:assets/Prefab/Reference/Saved.prefab  /  " + node
        for node in ("Caption", "Caption/Button", "Caption/Rich", "Caption/Toggle")
    }
    start = open_panel() + [act(14, "wait", ms=100)] + hover_click(34, entry(PRIMARY, SHARED), button=1)
    actions = start + hover_click(41, PREFIX + "delete") + [act(50, "wait", ms=100)]
    delete, before, after = run(exe, "dx_strings_project_delete_references", actions)
    assert_no_prefab_edit(delete, before, after)
    assert {key for key in delete["controls"] if key.startswith(PREFIX + "reference:")} == expected

    actions = start + hover_click(41, PREFIX + "rename")
    actions += ui.text_edit(48, PREFIX + "key", "NewSharedText", enter=False) + [act(62, "wait", ms=100)]
    rename, before, after = run(exe, "dx_strings_project_rename_references", actions)
    assert_no_prefab_edit(rename, before, after)
    assert {key for key in rename["controls"] if key.startswith(PREFIX + "reference:")} == expected
    assert primary.read_bytes() == original
    assert external.read_text(encoding="utf-8") == contents


def test_locale(exe, primary, product):
    translation = product / PRIMARY
    translation.write_bytes((HEADER + "\n" + f"{SHARED}\t0\tEnglish source\n").encode("utf-8"))
    original = primary.read_bytes()
    actions = open_panel() + pick_table(18, PRIMARY) + hover_click(30, PREFIX + "locale")
    actions += hover_click(36, PREFIX + "locale:en_US") + [act(41, "wait", ms=100)]
    actions += hover_click(46, entry(PRIMARY, SHARED))
    actions += hover_click(53, PREFIX + "edit")
    replacement = "Edited English translation"
    actions += ui.text_edit(60, PREFIX + "text", replacement, enter=False) + hover_click(71, PREFIX + "apply")
    report, before, after = run(exe, "dx_strings_edit_locale_file", actions)
    assert_no_prefab_edit(report, before, after)
    assert primary.read_bytes() == original
    revised_translation = (HEADER + "\n").encode() + encoded_row(SHARED, replacement, "utf-8", "\n")
    assert translation.read_bytes() == revised_translation
    actions = open_panel() + pick_table(18, PRIMARY)
    actions += hover_click(30, PREFIX + "locale") + hover_click(36, PREFIX + "locale:en_US")
    actions += [act(40, "wait", ms=100)]
    browse, _, _ = run(exe, "dx_strings_locale_fallback", actions)
    assert PREFIX + "row:Keep" in browse["controls"] and PREFIX + "row:" + SHARED in browse["controls"]

    fallback = "New English translation"
    actions += hover_click(46, entry(PRIMARY, "Keep")) + hover_click(53, PREFIX + "edit")
    actions += ui.text_edit(60, PREFIX + "text", fallback, enter=False) + hover_click(71, PREFIX + "apply")
    translated, before, after = run(exe, "dx_strings_locale_translate_fallback", actions)
    assert_no_prefab_edit(translated, before, after)
    assert primary.read_bytes() == original
    assert translation.read_bytes() == revised_translation + encoded_row("Keep", fallback, "utf-8", "\n")


def test_vk(exe):
    ui.PROJECT = ui.OUT / "Tools/CocosCreator/project"
    ui.PREFABS = ui.PROJECT / "assets/Fixtures"
    ui.PREFABS.mkdir(parents=True)
    (ui.PROJECT / "project.json").write_text('{"version":"2.4.9"}', encoding="utf-8")
    report, before, after = run(exe, "vk_strings_entry_absent", [])
    if "menu-tools" in report["controls"]:
        report, before, after = run(exe, "vk_strings_tools_menu", hover_click(4, "menu-tools"))
    assert_no_prefab_edit(report, before, after)
    assert ENTRY not in report["controls"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--stage", choices=("usage", "inspector", "crud", "references", "locale", "vk", "table-filter", "refresh", "dialog-width", "dialog-close"))
    args = parser.parse_args()
    with TemporaryDirectory(prefix="dx-localization-") as directory:
        root = Path(directory)
        setup(root, None)
        primary, tips = source_tables(root / "JX3Native/ui")
        exe = args.exe.resolve()
        if args.stage in (None, "usage"):
            test_usage(exe)
        if args.stage in (None, "inspector"):
            test_inspector_binding(exe)
        if args.stage in (None, "crud"):
            test_crud(exe, primary, tips)
            test_cancel_duplicate(exe, primary, tips)
        if args.stage in (None, "dialog-width"):
            test_edit_dialog_width(exe)
        if args.stage in (None, "dialog-close"):
            test_dialog_close(exe, primary)
        if args.stage in (None, "references"):
            test_project_references(exe, primary)
        if args.stage in (None, "locale"):
            test_locale(exe, primary, root / "JX3Native/i18n/en_US/ui")
        if args.stage in (None, "table-filter"):
            test_table_filter(exe, root / "JX3Native/ui")
        if args.stage in (None, "refresh"):
            test_refresh(exe, primary)
        if args.stage in (None, "vk"):
            test_vk(exe)


if __name__ == "__main__":
    main()
