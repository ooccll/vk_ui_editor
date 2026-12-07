"""DX Button Inspector and disk round trips in an isolated product layout."""
import argparse
import json
import os
import shutil
import subprocess
import re
import math
import plistlib
from PIL import Image, ImageDraw
from pathlib import Path
from tempfile import TemporaryDirectory

import gui_inspector_edit as ui
from gui_list_view import hover_click


def fixture():
    label = ui.label(3, "Caption")
    label.update({"_isSystemFontUsed": False, "_N$file": {"__uuid__": FONT}})
    return [{"__type__": "cc.Prefab", "data": ui.ref(1)},
            ui.node("Button", components=(2,), children=(3, 5)),
            {"__type__": "cc.Button", "node": ui.ref(1), "_enabled": True, "clickEvents": []},
            ui.node("Caption", parent=1, components=(4,)), label,
            ui.node("Glow", parent=1, components=(6,)),
            {"__type__": "cc.SFX", "node": ui.ref(5), "_enabled": True, "pssPath": ""}]


FONT = "edd874ab-0650-4a9e-a412-20c91fbec997"


def run(name, actions=(), data=None):
    return ui.run(EXE, name, list(actions), data=fixture() if data is None else data,
                  frames=max((a["frame"] for a in actions), default=5) + 10)


def act(frame, op, **kwargs):
    return {"frame": frame, "op": op, **kwargs}


def export_binary(data, key):
    source = ui.PREFABS / "Roundtrip.prefab"
    source.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")
    schema = (ui.ROOT / "gui_imgui/inspector_schema_data.h").read_text("utf-8")
    defaults = json.loads(re.search(r'R"COMPS\((.*?)\)COMPS"', schema, re.S)[1])
    request = ui.OUT / "request.json"
    request.write_text(json.dumps({"prefab": str(source), "cache_dir": str(ui.OUT / "cache"),
                                   "defaults": defaults}), encoding="utf-8")
    result = subprocess.run(["node", str(ui.ROOT / "tools/ccreator_export.js"), str(request)],
                            capture_output=True, encoding="utf-8", check=False)
    response = json.loads(result.stdout)
    assert response["ok"], response
    plugin = ui.PROJECT / "packages/creator-luacpp-support"
    subprocess.run([plugin / "bin/flatc.exe", "-t", "--strict-json", "--defaults-json", "-o", ui.OUT,
                    plugin / "CreatorReader.fbs", "--", response["binary_path"]], check=True, capture_output=True)
    def walk(value):
        if isinstance(value, dict):
            if key in value: yield value[key]
            for child in value.values(): yield from walk(child)
        if isinstance(value, list):
            for child in value: yield from walk(child)
    return next(walk(json.loads((ui.OUT / "Roundtrip.prefab.json").read_text("utf-8"))))


def test_label():
    key = "2:/labelTransTarget"
    idle, before, after = run("label_defaults")
    assert key + ":choose" in idle["controls"] and before == after
    assert "2:/normalFontSchemeId" not in idle["controls"]
    actions = hover_click(5, key + ":choose") + hover_click(12, "node-choice:3") + hover_click(19, "reference-confirm")
    actions += hover_click(27, "2:/normalFontSchemeId") + hover_click(34, "2:/normalFontSchemeId:option:7  标题")
    actions += [act(42, "undo"), act(44, "tree-checkpoint"), act(47, "redo"), act(50, "save")]
    report, _, after = run("label_bind_scheme", actions)
    reverted = next(e["document"] for e in report["events"] if e["op"] == "tree-checkpoint")
    assert reverted[2]["labelTransTarget"] == ui.ref(3) and "normalFontSchemeId" not in reverted[2]
    saved = json.loads(after)
    assert saved[2]["normalFontSchemeId"] == 7 and not report["error"]
    if NATIVE:
        trans = export_binary(saved, "transObject")
        assert trans["labelTarget"] == "Caption" and trans["fontSchemes"]["normalId"] == 7, trans
    reopened, _, _ = run("label_reopen", data=saved)
    assert reopened["propertyLabels"][key + ":value"] == "Caption"
    assert reopened["propertyLabels"]["2:/normalFontSchemeId:value"] == "7  标题"
    bitmap = json.loads(after)
    bitmap[1]["_children"].append(ui.ref(7))
    bitmap.append(ui.node("Bitmap",parent=1,components=(8,)))
    other = ui.label(7,"Bitmap")
    other.update({"_isSystemFontUsed":False, "_N$file":{"__uuid__":"invalid-font-asset"}})
    bitmap.append(other)
    move = hover_click(5,key+":choose") + hover_click(12,"node-choice:7") + hover_click(19,"reference-confirm")
    rejected, before_bad, after_bad = run("label_reject_font_rebind",move,bitmap)
    assert "TTF" in rejected["error"] and rejected["document"]==bitmap and before_bad==after_bad
    clear = hover_click(5, key + ":choose") + hover_click(12, "node-choice:None") + hover_click(19, "reference-confirm")
    report, _, after = run("label_clear", clear + [act(28,"save")], saved)
    assert json.loads(after)[2]["normalFontSchemeId"] == -1 and json.loads(after)[2]["labelTransTarget"] is None


def test_sfx():
    toggle = "2:/buttonSFXEnabled"
    slot = "2:/hoverSFX"
    actions = hover_click(5, toggle) + hover_click(12, slot + ":choose")
    actions += hover_click(19, "node-choice:5") + hover_click(26, "reference-confirm") + [act(35,"save")]
    report, _, after = run("sfx_bind", actions)
    saved = json.loads(after)
    assert saved[2]["hoverSFX"] == ui.ref(5) and saved[2]["buttonSFXEnabled"] and not report["error"]
    if NATIVE:
        assert export_binary(saved, "stateSFX")["slots"] == ["", "Glow", "", ""]
    report, _, after = run("sfx_disable_retain", hover_click(5,toggle) + [act(12,"save")], saved)
    disabled = json.loads(after)
    assert disabled[2]["hoverSFX"] == ui.ref(5) and not disabled[2]["buttonSFXEnabled"]
    report, _, _ = run("sfx_reopen", hover_click(5,toggle), disabled)
    assert report["propertyLabels"][slot + ":value"] == "Glow"
    invalid = fixture()
    invalid[2]["buttonSFXEnabled"] = True
    invalid[6]["_enabled"] = False
    actions = hover_click(5,slot + ":choose") + hover_click(12,"node-choice:5") + hover_click(19,"reference-confirm")
    report, before, after = run("sfx_disabled_target", actions, invalid)
    assert report["document"] == invalid and before == after and not report["dirty"]


def test_tips():
    toggle = "2:/buttonTipsEnabled"
    key = "2:/buttonTipsKey"
    position = "2:/buttonTipsPosition"
    direction = "2:/buttonTipsAlignment"
    start = hover_click(5,toggle) + [act(10,"scroll",y=1500)]
    actions = start + ui.text_edit(15,"2:/buttonTipsText","手填提示",enter=False)
    actions += hover_click(25,position) + hover_click(33,position+":option:按方向") + [act(38,"scroll",y=2500)]
    actions += ui.text_edit(45,"2:/buttonTipsOffsetX","12") + [act(56,"save")]
    report, _, after = run("tips_manual",actions)
    manual = json.loads(after)
    assert manual[2]["buttonTipsText"] == "手填提示" and manual[2]["buttonTipsOffsetX"] == 12, manual[2]
    if NATIVE:
        tips = export_binary(manual,"tips")
        assert tips["content"] == "手填提示" and tips["offsetX"] == 12 and tips["position"] == 0, tips
        assert tips["alignment"] == 1, tips
    legacy = json.loads(after)
    legacy[2]["buttonTipsAlignment"] = 0
    show_direction = [act(3, "scroll", y=2500)]
    report, before, after = run("tips_legacy_read", show_direction, legacy)
    assert before == after and report["propertyLabels"][direction + ":value"] == "中上"
    report, _, after = run("tips_legacy_save", [act(7, "save")], legacy)
    assert json.loads(after)[2]["buttonTipsAlignment"] == 3 and report["document"][2]["buttonTipsAlignment"] == 3
    if NATIVE:
        assert export_binary(legacy, "tips")["alignment"] == "TOP_CENTER"
    choose_middle = show_direction + hover_click(9, direction)
    choose_middle += ui.wheel(14, direction + ":option:左中", -6) + hover_click(20, direction + ":option:居中")
    report, _, after = run("tips_choose_middle", choose_middle + [act(27, "save")], manual)
    assert json.loads(after)[2]["buttonTipsAlignment"] == 10, report["propertyLabels"]
    if NATIVE:
        assert export_binary(json.loads(after), "tips")["alignment"] == "MIDDLE"
    actions = [act(3,"scroll",y=1450)] + hover_click(8,key+":choose") + hover_click(17,key+":entry:Register")
    actions += [act(24,"undo"),act(26,"tree-checkpoint"),act(30,"redo"),act(34,"save")]
    report, _, after = run("tips_localized",actions,manual)
    before_binding = next(e["document"][2] for e in report["events"] if e["op"]=="tree-checkpoint")
    assert "buttonTipsKey" not in before_binding and "buttonTipsTable" not in before_binding
    localized = json.loads(after)
    assert localized[2]["buttonTipsKey"] == "Register" and localized[2]["buttonTipsTable"] == "Scheme/Case/string_ui.txt"
    report, _, _ = run("tips_reopen",data=localized)
    assert report["propertyLabels"][key+":content"]=="注册\n账号"
    if NATIVE:
        tips = export_binary(localized,"tips")
        assert tips["content"] == "手填提示" and tips["textRef"]["key"]=="Register", tips
    actions = [act(3,"scroll",y=1450)] + hover_click(8,key+":clear") + [act(17,"save")]
    report, _, after = run("tips_clear",actions,localized)
    assert json.loads(after)[2]["buttonTipsKey"] == "" and json.loads(after)[2]["buttonTipsText"]=="手填提示"
    full = fixture()
    full[2]["buttonTipsEnabled"] = True
    for i in range(5):
        full[3]["_components"].append(ui.ref(len(full)))
        full.append({"__type__":"cc.Localization","node":ui.ref(3),"key":"existing",
                     "tablePath":f"Scheme/Case/string_{i}.txt","_enabled":True})
    actions = [act(3,"scroll",y=1450)] + hover_click(8,key+":choose") + hover_click(17,key+":entry:Register")
    report, before, after = run("tips_table_limit",actions,full)
    assert "5" in report["error"] and report["document"] == full and before == after


def test_tip_placement():
    def capture(kind, position, direction, x=.5, offset_x=0, offset_y=0):
        root = ui.node("Root", children=(2,))
        root["_contentSize"].update(width=720, height=440)
        button = {"__type__": "cc." + kind, "node": ui.ref(2), "_enabled": True,
                  "buttonTipsEnabled": True, "buttonTipsText": "Fallback tip",
                  "buttonTipsTable": "Scheme/Case/string_ui.txt", "buttonTipsKey": "Missing",
                  "buttonTipsPosition": position, "buttonTipsAlignment": direction,
                  "buttonTipsOffsetX": offset_x, "buttonTipsOffsetY": offset_y}
        label = ui.label(2, kind)
        label["_N$overflow"] = 1
        data = [{"__type__": "cc.Prefab", "data": ui.ref(1)}, root,
                ui.node(kind, parent=1, components=(3, 4)), button, label]
        actions = hover_click(3, "menu-view") + hover_click(9, "menu-move-tool")
        actions += [act(16, "hover", target="preview-view", x=x, y=.5)]
        report, before, after = run(f"{kind}_tip_{position}_{direction}_{x}_{offset_x}_{offset_y}", actions, data)
        assert before == after and report["buttonHoverTip"] == "Fallback tip", report.get("previewHoverName")
        controls = report["controls"]
        return controls["button-hover-tip"], controls["button-hover-tip-source"], controls["preview-view"]

    def center(rect):
        return (rect[0] + rect[2]) / 2, (rect[1] + rect[3]) / 2

    automatic, source, _ = capture("Button", 0, 1)
    assert automatic[0] > source[2] and automatic[1] > source[3], (automatic, source)
    centered, source, _ = capture("Button", 0, 10, offset_x=16, offset_y=16)
    offset_x = center(centered)[0] - center(source)[0]
    offset_y = center(source)[1] - center(centered)[1]
    assert offset_x > 3 and abs(offset_x - offset_y) < 3, (centered, source)
    above, source, _ = capture("Button", 0, 0)
    assert above[3] < source[1] and abs(center(above)[0] - center(source)[0]) < 3, (above, source)

    side_left, _, _ = capture("Toggle", 1, 10, x=.47)
    side_right, _, _ = capture("Toggle", 1, 10, x=.53)
    assert side_left == side_right, (side_left, side_right)
    follow_left, _, _ = capture("Toggle", 2, 10, x=.47)
    follow_right, _, _ = capture("Toggle", 2, 10, x=.53)
    assert follow_right[0] - follow_left[0] > 10 and follow_left[1] == follow_right[1], (follow_left, follow_right)
    fixed, source, view = capture("Toggle", 3, 10)
    assert fixed[0] > center(view)[0] and fixed[1] > center(view)[1], (fixed, view)
    assert fixed[0] >= source[2] or fixed[1] >= source[3], (fixed, source)


def canvas_click(frame,x,y,button=0):
    return [act(frame-1,"hover",target="polygon:canvas",x=x,y=y),
            act(frame,"click",target="polygon:canvas",x=x,y=y,button=button),
            act(frame+1,"release",target="polygon:canvas",x=x,y=y,button=button)]


def test_polygon():
    key = "2:/buttonHitPolygonEnabled"
    start = [act(3,"scroll",y=1600)] + hover_click(7,key) + hover_click(15,key+":edit")
    actions = start + canvas_click(22,.1,.9) + canvas_click(27,.8,.9) + canvas_click(32,.1,.1)
    actions += hover_click(39,"polygon:apply") + [act(46,"save")]
    report, _, after = run("polygon_manual",actions)
    saved = json.loads(after)
    triangle = json.loads(saved[2]["buttonHitPolygon"])
    assert triangle == [{"x":.1,"y":.1},{"x":.8,"y":.1},{"x":.1,"y":.9}],triangle
    if NATIVE:
        points = export_binary(saved,"hitPolygon")
        assert len(points)==3 and abs(points[1]["x"]-.8)<1e-5, points
    edit = [act(3,"scroll",y=1600)] + hover_click(7,key+":edit")
    report, before, after = run("polygon_reopen",edit,saved)
    assert report["propertyLabels"]["polygon:points"]=="3" and report["propertyLabels"]["polygon:image"]=="ready"
    assert before==after
    move = [act(14,"click",target="polygon:canvas",x=.8,y=.9),act(17,"hover",target="polygon:canvas",x=.7,y=.8),
            act(20,"release",target="polygon:canvas",x=.7,y=.8)]
    actions=edit + move + canvas_click(25,.1,.1,1) + hover_click(31,"polygon:apply")
    report, before, after = run("polygon_reject_two",actions,saved)
    assert report["propertyLabels"]["polygon:error"] and report["propertyLabels"]["polygon:points"]=="2" and before==after
    actions=edit+move+hover_click(26,"polygon:apply")+[act(31,"undo"),act(33,"tree-checkpoint"),act(36,"redo"),act(40,"save")]
    report, _, after=run("polygon_drag_undo",actions,saved)
    assert next(e["document"] for e in report["events"] if e["op"]=="tree-checkpoint")[2]==saved[2]
    assert json.loads(json.loads(after)[2]["buttonHitPolygon"])[1]=={"x":.7,"y":.2}
    mask = Image.new("RGBA",(40,20))
    ImageDraw.Draw(mask).rectangle((4,2,31,15),fill=(0,0,0,255))
    mask.save(ui.OUT/"mask.png")
    actions=edit+ui.text_edit(15,"polygon:mask",str(ui.OUT/"mask.png"))+hover_click(24,"polygon:generate")
    report,_,after=run("polygon_mask",actions+hover_click(31,"polygon:apply")+[act(38,"save")],saved)
    masked=json.loads(json.loads(after)[2]["buttonHitPolygon"])
    assert {(p["x"],p["y"]) for p in masked}=={(.1,.9),(.8,.9),(.8,.2),(.1,.2)},masked
    ImageDraw.Draw(mask).rectangle((12,6,19,12),fill=(0,0,0,0))
    mask.save(ui.OUT/"mask.png")
    report,before,after=run("polygon_mask_hole",actions,saved)
    assert "内孔" in report["propertyLabels"]["polygon:error"] and before==after
    crossing=edit+hover_click(14,"polygon:clear")+canvas_click(19,.1,.1)+canvas_click(24,.9,.9)
    crossing+=canvas_click(29,.1,.9)+canvas_click(34,.9,.1)+hover_click(40,"polygon:apply")
    report,before,after=run("polygon_reject_crossing",crossing,saved)
    assert "相交" in report["propertyLabels"]["polygon:error"] and before==after
    actions=edit+hover_click(16,"polygon:clear")+hover_click(23,"polygon:apply")+[act(29,"save")]
    _,_,after=run("polygon_clear",actions,saved)
    assert json.loads(after)[2]["buttonHitPolygon"]==""
    legacy = fixture()
    legacy[2].update(buttonHitPolygonEnabled=True,buttonHitPolygon=json.dumps([
        {"x":.5+.45*math.cos(i*2*math.pi/80),"y":.5+.45*math.sin(i*2*math.pi/80)} for i in range(80)]))
    _,_,after=run("polygon_legacy_reduce",edit+hover_click(17,"polygon:apply")+[act(25,"save")],legacy)
    assert 3<=len(json.loads(json.loads(after)[2]["buttonHitPolygon"]))<=50


def write_hover_atlas():
    atlas_uuid = "c9f17993-54fb-4b75-a7e4-10fc4500c0d7"
    texture_uuid = "168e888e-4a5c-4710-87c5-c92069bcc327"
    atlas = ui.PROJECT / "assets/UIAtlas/Hover"
    atlas.parent.mkdir(exist_ok=True)
    frames, sub_metas = {}, {}
    colors = ((0, 255, 0), (255, 0, 0), (0, 0, 255), (255, 255, 0))
    image = Image.new("RGBA", (64, 16))
    for i, (name, color) in enumerate(zip(("Glow_10.png", "Glow_2.png", "Normal.png", "Hover.png"), colors)):
        image.paste(color + (255,), (16*i, 0, 16*(i+1), 16))
        frames[name] = {"frame": f"{{{{{16*i},0}},{{16,16}}}}", "offset": "{0,0}", "rotated": False,
                        "sourceColorRect": "{{0,0},{16,16}}", "sourceSize": "{16,16}"}
        sub_metas[name] = {"uuid": f"a194ad0f-1b1a-4ee2-9b4a-b61a9b36509{i}", "importer": "sprite-frame",
                           "trimX": 16*i, "trimY": 0, "width": 16, "height": 16,
                           "rawWidth": 16, "rawHeight": 16, "rawTextureUuid": texture_uuid}
    image.save(atlas.with_suffix(".png"))
    atlas.with_suffix(".png.meta").write_text(json.dumps({"uuid": texture_uuid, "importer": "texture"}), "utf-8")
    atlas.with_suffix(".plist").write_bytes(plistlib.dumps({
        "frames": frames, "metadata": {"format": 2, "size": "{64,16}", "textureFileName": "Hover.png"}}))
    atlas.with_suffix(".plist.meta").write_text(json.dumps({
        "uuid": atlas_uuid, "importer": "sprite-atlas", "type": "Texture Packer",
        "rawTextureUuid": texture_uuid, "subMetas": sub_metas}), "utf-8")

    def frame_ref(name):
        return {"__uuid__": sub_metas[name]["uuid"]}

    return atlas_uuid, frame_ref, colors


def test_normal_preview():
    _, frame_ref, colors = write_hover_atlas()
    data = [
        {"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node("Button", components=(2,), children=(3,)),
        {"__type__": "cc.Button", "node": ui.ref(1), "_enabled": True, "_N$transition": 2,
         "_N$target": ui.ref(3), "_N$normalSprite": frame_ref("Normal.png")},
        ui.node("Target", parent=1, components=(4,)),
        {"__type__": "cc.Sprite", "node": ui.ref(3), "_enabled": True, "_sizeMode": 1,
         "_spriteFrame": None, "_isTrimmedMode": True},
    ]
    for backend in ("gpu", "cpu"):
        files = [ui.OUT / f"normal_{backend}_{phase}.png" for phase in ("fallback", "authored", "cleared", "disabled")]
        capture = [act(frame, "preview-save", path=str(file)) for frame, file in zip((6, 16, 27, 38), files)]
        actions = [capture[0], act(9, "tree-checkpoint"),
            act(12, "set", id=4, path="/_spriteFrame", value=frame_ref("Hover.png")), capture[1],
            act(22, "set", id=4, path="/_spriteFrame", value=None), capture[2],
            act(33, "set", id=2, path="/_N$interactable", value=False), capture[3],
            act(42, "save")]
        report, _, after = ui.run(EXE, f"normal_button_{backend}", actions, data=data,
                                  frames=48, extra=("--preview-renderer", backend))
        assert report["renderer"] == backend, report["gpuFallback"]
        pixels = []
        for path in files:
            with Image.open(path) as preview:
                pixels.append(preview.getpixel((preview.width // 2, preview.height // 2))[:3])
        assert pixels[:3] == [colors[2], colors[3], colors[2]] and pixels[3] != colors[2], pixels
        checkpoint = next(e for e in report["events"] if e["op"] == "tree-checkpoint")
        assert not checkpoint["dirty"] and checkpoint["document"][4]["_spriteFrame"] is None
        assert json.loads(after)[4]["_spriteFrame"] is None


def test_hover_animation():
    atlas_uuid, frame_ref, colors = write_hover_atlas()
    for kind, backend in (("Button", "gpu"), ("Toggle", "cpu")):
        button = {"__type__": "cc." + kind, "node": ui.ref(1), "_enabled": True,
                  "_N$interactable": True, "transition": 2, "clickEvents": [], "checkEvents": []}
        data = [{"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node(kind, components=(2,)), button]
        if kind == "Button":
            button.update({"_N$target": ui.ref(3), "hoverSprite": frame_ref("Hover.png")})
            data[1]["_children"] = [ui.ref(3)]
            data += [ui.node("Background", parent=1, components=(4,)),
                     {"__type__": "cc.Sprite", "node": ui.ref(3), "_enabled": True,
                      "_spriteFrame": frame_ref("Normal.png"), "_isTrimmedMode": True}]
        elif NATIVE:
            button["_N$normalSprite"] = frame_ref("Normal.png")

        enable, atlas_key, group = ("2:/hoverFrameAnim" + field for field in ("Enabled", "Atlas", "Group"))
        group_option = group + ":option:Glow (2 帧)"
        report, before, after = run(kind + "_hover_default", data=data)
        assert enable in report["controls"] and atlas_key not in report["controls"] and before == after
        actions = [act(3, "scroll", y=1500)] if kind == "Toggle" else []
        actions += hover_click(5, enable)
        if kind == "Toggle":
            actions.append(act(10, "scroll", y=1500))
        actions += hover_click(13, atlas_key)
        actions += hover_click(21, "asset-choice:" + atlas_uuid) + hover_click(29, "reference-confirm")
        actions += hover_click(37, group) + hover_click(44, group_option)
        actions += [act(50, "undo"), act(52, "tree-checkpoint"), act(55, "redo")]
        loops = 1 if kind == "Button" else 0
        actions += ui.text_edit(60, "2:/hoverFrameAnimPlayCount", str(loops))
        actions += ui.text_edit(73, "2:/hoverFrameAnimSpeed", "0.05") + [act(84, "save")]
        report, _, after = run(kind + "_hover_configure", actions, data)
        reverted = next(e["document"][2] for e in report["events"] if e["op"] == "tree-checkpoint")
        assert "hoverFrameAnimGroup" not in reverted and reverted["hoverFrameAnimAtlas"] == {"__uuid__": atlas_uuid}
        data = json.loads(after)
        saved = data[2]
        assert saved["hoverFrameAnimEnabled"] and saved["hoverFrameAnimAtlas"] == {"__uuid__": atlas_uuid}
        assert saved["hoverFrameAnimGroup"] == "Glow" and saved["hoverFrameAnimSpeed"] == .05
        assert saved.get("hoverFrameAnimPlayCount", 1) == loops
        if NATIVE:
            exported = export_binary(data, "hoverFrameAnim")
            assert exported["frames"] == ["Glow_2.png", "Glow_10.png"] and exported["playCount"] == loops, exported
            assert abs(exported["speed"] - .05) < 1e-6, exported

        def capture(frame, name):
            return act(frame, "preview-save", path=str(ui.OUT / (kind + "_" + name + ".png")))

        enter = {"target": "preview-view"}
        leave = {"target": "preview-view", "x": .05, "y": .05}
        actions = [act(i, "frame-delta", seconds=.75 if i in (11, 15) else .001) for i in range(32)]
        actions += [act(4, "hover", **leave), capture(7, "idle"),
                   act(9, "hover", **enter), capture(10, "first"),
                   capture(14, "second"), capture(18, "completed"),
                   act(19, "hover", **leave), capture(21, "left"),
                   act(23, "hover", **enter), capture(24, "reentered"),
                   act(25, "set", id=2, path="/_N$interactable", value=False), capture(29, "disabled")]
        report, before, after = ui.run(EXE, kind + "_hover_play", actions, data=data, frames=32,
                                      extra=("--preview-renderer", backend))
        assert before == after
        assert report["propertyLabels"][group + ":value"] == "Glow (2 帧)"
        assert report["renderer"] == backend, report["gpuFallback"]

        def pixel(name):
            with Image.open(ui.OUT / (kind + "_" + name + ".png")) as captured:
                return captured.getpixel((captured.width // 2, captured.height // 2))[:3]

        observed = {name: pixel(name) for name in ("idle", "first", "second", "completed", "left", "reentered", "disabled")}
        assert observed["first"] == observed["reentered"] == colors[1], observed
        assert observed["second"] == colors[0], observed
        assert observed["completed"] == colors[3 if kind == "Button" else 1], observed
        assert observed["idle"] == observed["left"] == observed["disabled"] != colors[1], observed


def test_combined():
    data=fixture()
    data[2].update(labelTransTarget=ui.ref(3),normalFontSchemeId=7,
                   buttonSFXEnabled=True,hoverSFX=ui.ref(5),
                   buttonTipsEnabled=True,buttonTipsTable="Scheme/Case/string_ui.txt",buttonTipsKey="Register",
                   buttonHitPolygonEnabled=True,buttonHitPolygon='[{"x":0,"y":0},{"x":1,"y":0},{"x":0,"y":1}]')
    groups=("labelTransTarget","buttonSFXEnabled","buttonTipsEnabled","buttonHitPolygonEnabled")
    report,before,after=run("combined_reopen",data=data)
    assert before==after and not report["dirty"]
    assert all("2:/"+group+":label" in report["propertyLabels"] for group in groups)
    if NATIVE:
        for key in ("transObject","stateSFX","tips","hitPolygon"):
            assert export_binary(data,key), key
    ui.PROJECT=ui.OUT/"Tools/CocosCreator/project"
    ui.PREFABS=ui.PROJECT/"assets/Fixtures"
    ui.PREFABS.mkdir(parents=True)
    vk = fixture()
    vk[2].update(hoverFrameAnimEnabled=True, hoverFrameAnimGroup="Glow")
    report,before,after=run("vk_button",data=vk)
    assert before==after and all("2:/"+group+":label" not in report["propertyLabels"]
                                 for group in (*groups, "hoverFrameAnimEnabled", "hoverFrameAnimGroup"))


def main():
    global EXE, NATIVE
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--creator-project", type=Path, help="Use this DX project's original exporter and FlatBuffers schema")
    parser.add_argument("--stage", choices=["label","sfx","tips","tip-placement","polygon","normal","hover"], help="Run one stage of the integration")
    args = parser.parse_args()
    NATIVE = args.creator_project
    EXE = args.exe.resolve()
    os.environ.setdefault("PREFAB_TEST_DISABLE_SFX_WARMUP", "1")
    with TemporaryDirectory(prefix="dx-button-") as root:
        ui.OUT = Path(root)
        ui.PROJECT = ui.OUT / "Tools/CocosCreator/project_hd"
        ui.PREFABS = ui.PROJECT / "assets/Fixtures"
        ui.PREFABS.mkdir(parents=True)
        (ui.PROJECT / "settings").mkdir()
        (ui.PROJECT / "project.json").write_text('{"version":"2.4.9","ui_solution":"hd"}')
        (ui.PROJECT / "settings/creator-luacpp-support.json").write_text('{"path":"../../../JX3Native/ui"}')
        resources = ui.OUT / "JX3Native/ui"
        schemes = resources / "Scheme/Elem/Font.ini"
        schemes.parent.mkdir(parents=True)
        schemes.write_bytes("[7]\r\nName=标题\r\nFontID=0\r\nColor=white\r\n".encode("gb18030"))
        (schemes.parent / "fontlist.ini").write_text("[0]\nName=Caption\nFile=Fonts/Caption.ttf\nSize=16\n")
        (schemes.parent / "Color.txt").write_text("white 255 255 255\nblack 0 0 0\n")
        strings = resources / "Scheme/Case/string_ui.txt"
        strings.parent.mkdir(parents=True)
        strings.write_bytes("ID\tLength\tString\r\nRegister\t0\t注册\\n账号\r\n".encode("gb18030"))
        fonts = resources / "Fonts"
        fonts.mkdir()
        shutil.copyfile(Path(os.environ["WINDIR"]) / "Fonts/arial.ttf", fonts / "Caption.ttf")
        (fonts / "Caption.ttf.meta").write_text(json.dumps({"uuid": FONT, "importer":"ttf-font"}))
        shutil.copytree(fonts, ui.PROJECT / 'assets/Fonts')
        if NATIVE:
            import _winapi
            _winapi.CreateJunction(str(NATIVE / "packages"), str(ui.PROJECT / "packages"))
            engine = ui.PROJECT.parent / "engine"
            engine.mkdir()
            (engine / "package.json").write_text('{"version":"2.4.9"}')
        for name, test in (("label",test_label),("sfx",test_sfx),("tips",test_tips),("tip-placement",test_tip_placement),("polygon",test_polygon),
                           ("normal",test_normal_preview),("hover",test_hover_animation)):
            if args.stage in (None,name):
                test()
        if not args.stage:
            test_combined()


if __name__ == "__main__":
    main()
