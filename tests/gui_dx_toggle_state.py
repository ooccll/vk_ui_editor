"""Exercise the DX Toggle Inspector, eight preview states, and native export."""
import argparse
import json
import os
import plistlib
from collections import Counter
from pathlib import Path
from tempfile import TemporaryDirectory

from PIL import Image

import gui_inspector_edit as ui
from gui_dx_button import act, export_binary
from gui_dx_label import FONT_UUID, setup, write_string_table
from gui_list_view import hover_click


PHASES = ("normal", "hover", "pressed", "disabled")
STATES = tuple(f"{mode}-{phase}" for mode in ("unchecked", "checked") for phase in PHASES)
SPRITE_FIELDS = tuple(phase + "Sprite" for phase in PHASES) + tuple(
    "checked" + phase.title() + "Sprite" for phase in PHASES)
SFX_FIELDS = tuple(mode + phase.title() + "SFX" for mode in ("unchecked", "checked") for phase in PHASES)
FONTS = (("normalFontSchemeId", 10, "Normal", "white", (255, 255, 255)),
         ("hoverFontSchemeId", 11, "Hover", "red", (255, 0, 0)),
         ("pressedFontSchemeId", 12, "Pressed", "green", (0, 255, 0)),
         ("disabledFontSchemeId", 13, "Disabled", "blue", (0, 0, 255)),
         ("checkedNormalFontSchemeId", 14, "Checked", "gold", (255, 255, 0)))
OPTION_FONTS = (0, 1, 2, 3, 4, 4, 4, 3)
BACKGROUND_COLORS = tuple((40 + i * 12, 55, 90) for i in range(8))
EFFECT_COLORS = tuple((80, 120 + i * 14, 180) for i in range(8))
CHECK_COLOR = (235, 110, 30)
AUTHORED_COLOR = (87, 43, 112)
TABLE = "Scheme/Case/string_ui.txt"
TIP_KEY = "ToggleHint"
BASE_TIP = "切换提示"
EN_TIP = "Translated Toggle hint"
PREVIEW = "2:toggle-preview-state"


def write_atlas():
    prefix = ui.PROJECT / "assets/UIAtlas/ToggleStates"
    prefix.parent.mkdir()
    colors = ([(f"State_{i}", color) for i, color in enumerate(BACKGROUND_COLORS)] +
              [(f"Effect_{i}", color) for i, color in enumerate(EFFECT_COLORS)] +
              [("Check", CHECK_COLOR), ("Authored", AUTHORED_COLOR)])
    image = Image.new("RGBA", (len(colors) * 16, 16))
    frames, metas, references = {}, {}, {}
    texture_uuid = "a4000000-0000-4000-8000-000000000001"
    for i, (name, color) in enumerate(colors):
        x = i * 16
        image.paste(color + (255,), (x, 0, x + 16, 16))
        uuid = f"a4000000-0000-4000-8001-{i:012d}"
        filename = name + ".png"
        references[name] = {"__uuid__": uuid}
        frames[filename] = {"frame": f"{{{{{x},0}},{{16,16}}}}", "offset": "{0,0}", "rotated": False,
                            "sourceColorRect": "{{0,0},{16,16}}", "sourceSize": "{16,16}"}
        metas[filename] = {"uuid": uuid, "importer": "sprite-frame", "trimX": x, "trimY": 0,
                           "width": 16, "height": 16, "rawWidth": 16, "rawHeight": 16,
                           "rawTextureUuid": texture_uuid}
    image.save(prefix.with_suffix(".png"))
    prefix.with_suffix(".png.meta").write_text(json.dumps({"uuid": texture_uuid, "importer": "texture"}), "utf-8")
    prefix.with_suffix(".plist").write_bytes(plistlib.dumps({"frames": frames, "metadata": {
        "format": 2, "textureFileName": "ToggleStates.png", "size": f"{{{image.width},16}}"}}))
    prefix.with_suffix(".plist.meta").write_text(json.dumps({"uuid": "a4000000-0000-4000-8000-000000000002",
        "importer": "sprite-atlas", "type": "Texture Packer", "rawTextureUuid": texture_uuid,
        "subMetas": metas}), "utf-8")
    return references


def fixture(references):
    toggle = {"__type__": "cc.Toggle", "_enabled": True, "node": ui.ref(1),
              "_N$transition": 2, "_N$interactable": True, "_N$isChecked": True, "_N$target": ui.ref(3),
              "labelTransTarget": ui.ref(5), "checkMark": ui.ref(8), "checkEvents": [],
              "_N$enableAutoGrayEffect": False, "enableCheckedSprites": True, "_N$enableCheckedSprites": True,
              "stateSFXEnabled": True, "buttonTipsEnabled": True, "buttonTipsText": "Manual tip"}
    for i, field in enumerate(SPRITE_FIELDS):
        toggle[field] = references[f"State_{i}"]
        if i in (0, 4, 5, 7):
            toggle["_N$" + field] = toggle[field]
    for field, id_, _, _, _ in FONTS:
        toggle[field] = id_

    def node(name, components, width, height, x=0, y=0, parent=1, children=()):
        result = ui.node(name, parent=parent, components=components, children=children)
        result["_contentSize"].update(width=width, height=height)
        result["_trs"]["array"][:2] = [x, y]
        return result

    def sprite(owner, frame):
        return {"__type__": "cc.Sprite", "node": ui.ref(owner), "_enabled": True,
                "_spriteFrame": references[frame], "_type": 0, "_sizeMode": 0, "_isTrimmedMode": True}

    caption = ui.label(5, "MMMM")
    caption.update({"_N$file": {"__uuid__": FONT_UUID}, "_isSystemFontUsed": False})
    data = [{"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node("Toggle", components=(2,), children=(3, 5, 7)),
            toggle, node("Background", (4,), 128, 52), sprite(3, "Authored"),
            node("Caption", (6,), 160, 45, y=58), caption,
            node("Checkmark", (8,), 16, 16, x=-96), sprite(7, "Check")]
    for i, field in enumerate(SFX_FIELDS):
        owner = len(data)
        toggle[field] = ui.ref(owner)
        data[1]["_children"].append(ui.ref(owner))
        data.extend((node(f"Fx{i}", (owner + 1,), 16, 16, x=96, children=(owner + 2,)),
                     {"__type__": "cc.SFX", "node": ui.ref(owner), "_enabled": True, "pssPath": ""},
                     node(f"Marker{i}", (owner + 3,), 16, 16, parent=owner),
                     sprite(owner + 2, f"Effect_{i}")))
    return data


def run(exe, name, data, actions=(), backend="gpu", locale=""):
    frames = max((event["frame"] for event in actions), default=5) + 8
    return ui.run(exe, name, actions, frames=frames, data=data,
                  extra=("--preview-renderer", backend, "--preview-text-backend", "native",
                         "--preview-state", json.dumps({"show_background": False, "dx_locale": locale})))


def field_control(report, field, suffix=""):
    candidates = [f"2:/{prefix}{field}{suffix}" for prefix in ("", "_N$")]
    shown = [candidate for candidate in candidates if candidate in report["controls"]]
    assert len(shown) == 1, (candidates, shown)
    return shown[0]


def scroll_for(report, control):
    _, top, _, bottom = report["controls"]["inspector-content"]
    y = report["controls"][control][1]
    return act(3, "scroll", y=max(0, report["inspectorScroll"] + y - top - (bottom - top) * .35))


def assert_disk(report, after):
    data = json.loads(after)
    assert not report["dirty"] and not report["error"] and report["document"] == data
    return data


def test_inspector(exe, references):
    data = fixture(references)
    data[2]["enableCheckedSprites"] = data[2]["_N$enableCheckedSprites"] = False
    off, before, after = run(exe, "toggle_checked_group_off", data)
    assert before == after and "2:/checkedNormalSprite:choose" not in off["controls"]
    assert "2:/_N$checkedNormalSprite:choose" not in off["controls"]
    match_size = "2:/target:resize"
    actions = [scroll_for(off, match_size)] + hover_click(9, match_size)
    resized, _, disk = run(exe, "toggle_resize", data, actions + [act(22, "save")])
    assert json.loads(disk)[1]["_contentSize"] == data[3]["_contentSize"]
    reverted, _, _ = run(exe, "toggle_resize_undo", data, actions + [act(23, "undo")])
    assert reverted["document"][1]["_contentSize"] == data[1]["_contentSize"]
    # Use the evaluated Widget width rather than the stale serialized size or scaled bounds.
    from copy import deepcopy
    linked = deepcopy(data)
    linked[3]["_trs"]["array"][7] = 2
    linked[3]["_components"].append(ui.ref(len(linked)))
    linked.append({"__type__": "cc.Widget", "node": ui.ref(3), "_enabled": True,
                   "sizeAnchorWidth": True, "sizeAnchorTarget": ui.ref(7), "sizeAnchorWidthOffset": 9})
    _, _, disk = run(exe, "toggle_resize_layout_target", linked, actions + [act(22, "save")])
    assert json.loads(disk)[1]["_contentSize"]["width"] == linked[7]["_contentSize"]["width"] + 9
    missing = deepcopy(data)
    missing[2]["_N$target"] = None
    report, _, _ = run(exe, "toggle_resize_missing_target", missing, actions)
    assert not report["dirty"] and not report["canUndo"]
    enable = field_control(off, "enableCheckedSprites")
    actions = [scroll_for(off, enable)] + hover_click(8, enable) + [act(16, "save")]
    enabled, _, after = run(exe, "toggle_checked_group_enable", data, actions)
    saved = assert_disk(enabled, after)
    assert saved[2]["enableCheckedSprites"] and saved[2]["_N$enableCheckedSprites"]

    shown, _, _ = run(exe, "toggle_full_configuration", saved)
    for field in SPRITE_FIELDS:
        field_control(shown, field, ":choose")
    for field in SFX_FIELDS:
        field_control(shown, field, ":choose")
    for field, _, _, _, _ in FONTS:
        field_control(shown, field)
    assert "2:/labelTransTarget:choose" in shown["controls"] and PREVIEW in shown["controls"]

    checked_sprite = field_control(shown, "checkedNormalSprite", ":choose")
    actions = [scroll_for(shown, checked_sprite)] + hover_click(8, checked_sprite)
    actions += [act(16, "wait", ms=250)] + hover_click(29, "asset-choice:" + references["Authored"]["__uuid__"])
    actions += hover_click(36, "reference-confirm") + [act(45, "save")]
    edited, _, after = run(exe, "toggle_checked_sprite_alias", saved, actions)
    props = assert_disk(edited, after)[2]
    assert props["checkedNormalSprite"] == props["_N$checkedNormalSprite"] == references["Authored"]

    font = field_control(shown, "checkedNormalFontSchemeId")
    actions = [scroll_for(shown, font)] + ui.text_edit(8, font, "11 Hover", enter=False)
    actions += hover_click(17, font + ":choice:11") + [act(24, "save")]
    edited, _, after = run(exe, "toggle_choose_checked_font", saved, actions)
    assert assert_disk(edited, after)[2]["checkedNormalFontSchemeId"] == 11

    slot = field_control(shown, "checkedNormalSFX", ":choose")
    replacement = saved[2]["checkedHoverSFX"]
    actions = [scroll_for(shown, slot)] + hover_click(8, slot)
    actions += ui.text_edit(14, "reference-search", "Fx5", enter=False)
    actions += hover_click(24, f"node-choice:{replacement['__id__']}") + hover_click(31, "reference-confirm")
    edited, _, after = run(exe, "toggle_bind_state_sfx", saved, actions + [act(40, "save")])
    assert assert_disk(edited, after)[2]["checkedNormalSFX"] == replacement

    tip = "2:/buttonTipsKey"
    actions = [scroll_for(shown, tip + ":choose")] + hover_click(8, tip + ":choose")
    actions += hover_click(17, tip + ":entry:" + TIP_KEY) + [act(26, "save")]
    localized, _, after = run(exe, "toggle_bind_localized_tip", saved, actions)
    bound = assert_disk(localized, after)
    assert bound[2]["buttonTipsTable"] == TABLE and bound[2]["buttonTipsKey"] == TIP_KEY
    assert localized["propertyLabels"][tip + ":content"] == BASE_TIP
    return bound


def assert_pixels(path, index):
    colors = Counter()
    with Image.open(path) as image:
        for count, color in image.convert("RGBA").getcolors(maxcolors=65536):
            if color[3] >= 128:
                colors[color[:3]] += count
    assert [i for i, color in enumerate(BACKGROUND_COLORS) if colors.get(color, 0) > 100] == [index], (path, "background")
    assert [i for i, color in enumerate(EFFECT_COLORS) if colors.get(color, 0) > 8] == [index], (path, "effect")
    assert [i for i, row in enumerate(FONTS) if colors.get(row[-1], 0) > 8] == [OPTION_FONTS[index]], (path, "font")
    assert (colors.get(CHECK_COLOR, 0) > 8) == (index >= 4), (path, "checkmark")


def test_preview(exe, data, backend):
    states = (("initial", 4), *zip(STATES, range(8)), ("automatic", 4))
    actions, screenshots = [], []
    for i, (mode, index) in enumerate(states):
        frame = i * 13 + 2
        if mode != "initial":
            actions += hover_click(frame, PREVIEW) + hover_click(frame + 6, PREVIEW + ":option:" + mode)
        image = ui.OUT / f"toggle_{backend}_{mode}.png"
        screenshots.append((image, index))
        actions.append(act(frame + 10, "preview-save", path=str(image)))
    actions += hover_click(139, "menu-view") + hover_click(145, "menu-move-tool")
    actions += [act(151, "hover", target="preview-view"), act(156, "preview-checkpoint"),
                act(161, "hover", target="preview-language-menu"), act(166, "preview-checkpoint")]
    report, before, after = run(exe, f"toggle_states_{backend}", data, actions, backend, "en_US")
    assert before == after and not report["dirty"] and report["document"] == data
    assert report["renderer"] == backend, report["gpuFallback"]
    for image, index in screenshots:
        assert_pixels(image, index)
    tips = [event["buttonHoverTip"] for event in report["events"] if event["op"] == "preview-checkpoint"]
    assert tips == [EN_TIP, ""], (tips, report.get("previewHoverName"))


def test_export(data):
    assert export_binary(data, "enableCheckedSprites")
    exported = json.loads((ui.OUT / "Roundtrip.prefab.json").read_text("utf-8"))

    def find(value, key):
        if isinstance(value, dict):
            if key in value:
                yield value[key]
            for child in value.values():
                yield from find(child, key)
        elif isinstance(value, list):
            for child in value:
                yield from find(child, key)

    fields = ["backgroundSpritePath", *(field + "FrameName" for field in SPRITE_FIELDS[1:])]
    assert [next(find(exported, field)) for field in fields] == [f"State_{i}.png" for i in range(8)]
    assert next(find(exported, "checkedNormalFontSchemeId")) == 14
    assert next(find(exported, "fontSchemes")) == dict(normalId=10, hoverId=11, pressedId=12, disabledId=13)
    assert next(find(exported, "stateSFX"))["slots"] == ["Fx0", "Fx1", "Fx2", "Fx3", "", "Fx4", "Fx5", "Fx6", "Fx7", ""]
    tips = next(find(exported, "tips"))
    assert tips["content"] == data[2]["buttonTipsText"]
    assert tips["textRef"] == {"tablePath": TABLE, "key": TIP_KEY}


def test_vk(exe, data):
    ui.PROJECT = ui.OUT / "Tools/CocosCreator/project"
    ui.PREFABS = ui.PROJECT / "assets/Fixtures"
    ui.PREFABS.mkdir(parents=True)
    (ui.PROJECT / "project.json").write_text('{"version":"2.4.9"}', encoding="utf-8")
    report, before, after = run(exe, "vk_toggle_gating", data)
    assert before == after and not report["dirty"] and PREVIEW not in report["controls"]
    assert "2:/target:resize" not in report["controls"]
    for field in ("enableCheckedSprites", "labelTransTarget", "stateSFXEnabled", "buttonTipsEnabled"):
        assert all(f"2:/{prefix}{field}:label" not in report["propertyLabels"] for prefix in ("", "_N$")), field


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--creator-project", type=Path)
    parser.add_argument("--stage", choices=("inspector", "preview", "export", "vk"))
    args = parser.parse_args()
    if args.stage == "export" and not args.creator_project:
        parser.error("--stage export requires --creator-project")
    os.environ.setdefault("PREFAB_TEST_DISABLE_SFX_WARMUP", "1")
    with TemporaryDirectory(prefix="dx-toggle-") as folder:
        root = Path(folder)
        setup(root, args.creator_project)
        resources = root / "JX3Native/ui"
        schemes = "[0]\nName=Default\nFontID=0\nColor=white\n"
        schemes += "".join(f"[{id_}]\nName={name}\nFontID=0\nColor={color}\n" for _, id_, name, color, _ in FONTS)
        (resources / "Scheme/Elem/Font.ini").write_text(schemes, encoding="utf-8")
        write_string_table(resources, {TIP_KEY: BASE_TIP})
        write_string_table(root / "JX3Native/i18n/en_US/ui", {TIP_KEY: EN_TIP})
        references = write_atlas()
        data = fixture(references)
        data[2].update(buttonTipsTable=TABLE, buttonTipsKey=TIP_KEY)
        exe = args.exe.resolve()
        if args.stage in (None, "inspector"):
            data = test_inspector(exe, references)
        if args.stage in (None, "preview"):
            for backend in ("cpu", "gpu"):
                test_preview(exe, data, backend)
        if args.creator_project and args.stage in (None, "export"):
            test_export(data)
            print("PASS toggle_native_export")
        if args.stage in (None, "vk"):
            test_vk(exe, data)


if __name__ == "__main__":
    main()
