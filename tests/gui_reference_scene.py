"""Actual reference menus/gizmo plus GPU/CPU pixels, with no prefab serialization."""
import argparse
import copy
import json
import math
from pathlib import Path
from PIL import Image
import gui_inspector_edit as ui
from gui_list_view import hover_click
from gui_node_move import drag as tree_drag
from gui_move_gizmo import enable, drag as gizmo_drag, skeleton_node
from gui_workspace_tabs import key
from gui_reference_properties import percent_edit


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor.exe")
    ap.add_argument("--interactions-only", action="store_true")
    args = ap.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_reference_scene"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    textures = ui.PROJECT / "assets/Texture"
    textures.mkdir(parents=True, exist_ok=True)
    for name, color in (("red", (255, 0, 0, 255)), ("green", (0, 255, 0, 255))):
        path = textures / (name + ".png")
        Image.new("RGBA", (120, 120), color).save(path)
        path.with_suffix(".png.meta").write_text(json.dumps({"uuid": name + "-texture", "importer": "texture",
            "subMetas": {name: {"uuid": name, "importer": "sprite-frame", "rawTextureUuid": name + "-texture",
                "width": 120, "height": 120, "rawWidth": 120, "rawHeight": 120, "trimX": 0, "trimY": 0}}}), encoding="utf-8")
    reference = ui.OUT / "blue.png"
    Image.new("RGBA", (100, 80), (0, 0, 255, 255)).save(reference)
    data = [{"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node("Root", children=(2, 3)),
        ui.node("Red", parent=1, components=(4,)), ui.node("Green", parent=1, components=(5,))]
    data[1]["_contentSize"].update(width=1600, height=900)
    for n, name in ((2, "red"), (3, "green")):
        data[n]["_contentSize"].update(width=120, height=120)
        data.append({"__type__": "cc.Sprite", "node": ui.ref(n), "_enabled": True, "_spriteFrame": {"__uuid__": name},
            "_sizeMode": 0, "_type": 0})

    def create(frame=8, parent=1):
        return [{"frame": frame-2, "op": "reference-file-choice", "path": str(reference)}] + \
            hover_click(frame, f"node:{parent}", button=1) + hover_click(frame+5, "node-create-reference")

    prefix = hover_click(3, "back") + create()
    def run(name, actions=(), backend="gpu", base=None, fixture=None, changed=False, frames=76, extra=()):
        current = copy.deepcopy(data if fixture is None else fixture)
        png = ui.OUT / (name + "_pixels.png")
        r, before, after = ui.run(args.exe, name,
            (prefix if base is None else base) + list(actions) + [{"frame": frames-3, "op": "preview-save", "path": str(png)}],
            data=current, inspect=1, frames=frames,
            extra=("--preview-renderer", backend, "--preview-state", '{"show_background":false}', *extra))
        assert before == after
        if not changed:
            assert r["document"] == current and not r["dirty"] and not r["canUndo"] and not r["canRedo"]
        assert r["renderer"] == backend
        return r, Image.open(png).convert("RGBA")

    def children(r, parent=1):
        return [c["itemIndex"] for c in skeleton_node(r, parent)["children"]]
    def temp(r, id=-2):
        return next(n for n in r["temporaryReferences"] if n["id"] == id)
    def pixel(image, color, x=800, y=450):
        assert all(abs(a-b)<=2 for a,b in zip(image.getpixel((x,y)), color)), image.getpixel((x,y))
    def step(frame, direction, id=-2):
        return hover_click(frame, f"node:{id}", button=1) + hover_click(frame+4, "node-reference-move-" + direction)
    def opacity(frame, value):
        return [{"frame": frame, "op": "inspect", "id": -2}] + percent_edit(frame+3, str(value)) + hover_click(frame+12, "back")

    for backend in (() if args.interactions_only else ("gpu", "cpu")):
        baseline, image = run(backend+"_top", backend=backend)
        pixel(image, (0, 127, 128, 255))
        assert children(baseline) == [2,3,-2]
        raised, image = run(backend+"_up", step(22, "up"), backend)
        assert children(raised) == [2,-2,3]
        pixel(image, (0,255,0,255))
        down, image = run(backend+"_down", step(22,"up")+step(35,"down"), backend)
        assert children(down) == [2,3,-2]
        pixel(image, (0,127,128,255))
        first, _ = run(backend+"_first", step(22,"up")+step(35,"up")+step(48,"up"), backend)
        assert children(first) == [-2,2,3]
        hidden, image = run(backend+"_hidden", hover_click(22, "visibility:-2"), backend)
        pixel(image,(0,255,0,255)); assert not hidden["nodeTree"]["previewVisible"]["-2"]
        shown, image = run(backend+"_shown", hover_click(22,"visibility:-2")+hover_click(30,"visibility:-2"), backend)
        pixel(image,(0,127,128,255)); assert shown["nodeTree"]["previewVisible"]["-2"]
        ancestor, image = run(backend+"_ancestor_hidden", hover_click(22,"visibility:1"), backend)
        pixel(image,(0,0,0,0)); assert not ancestor["nodeTree"]["previewVisible"]["-2"]
        restored, image = run(backend+"_ancestor_show", hover_click(22,"visibility:1")+hover_click(30,"visibility:-2"), backend)
        pixel(image,(0,127,128,255))
        for name, target, y, expected in (("before",2,.1,[-2,2,3]),("between",2,.9,[2,-2,3]),("after",3,.9,[2,3,-2])):
            result, image = run(backend+"_drag_"+name, tree_drag(24,-2,target,y), backend)
            assert children(result) == expected
            pixel(image,(0,127,128,255) if name=="after" else (0,255,0,255))
        nested, image = run(backend+"_reparent", tree_drag(24,-2,2), backend)
        assert children(nested,2)==[-2] and temp(nested)["parent"]==2
        pixel(image,(0,255,0,255))
        for value in (0, 25, 100):
            _, image = run(f"{backend}_opacity_{value}",opacity(22,value),backend)
            pixel(image,(0,round(255*(1-value/100)),round(255*value/100),255))
        removed, image = run(backend+"_delete", [{"frame":22,"op":"inspect","id":-2}]+ui.click(26,"reference:delete"),backend)
        assert not removed["temporaryReferences"];pixel(image,(0,255,0,255))
        masked = copy.deepcopy(data)
        masked[1]["_components"]=[ui.ref(6)]
        masked.append({"__type__":"cc.Mask","node":ui.ref(1),"_enabled":True,"_type":0,"_inverted":False})
        masked[1]["_contentSize"].update(width=40,height=40)
        _, image = run(backend+"_mask",backend=backend,fixture=masked)
        pixel(image,(0,127,128,255));pixel(image,(0,0,0,0),830,450)
        faded = copy.deepcopy(data); faded[1]["_opacity"]=128
        _, image = run(backend+"_parent_alpha",backend=backend,fixture=faded)
        # Red then green at 128/255, reference at (128/255)*0.5.
        pixel(image,(48,96,64,207))
        transform_data = copy.deepcopy(data)
        transform_data[1]["_eulerAngles"]["z"]=90
        transform_data[1]["_trs"]["array"][7:9]=[-2,1]
        transform_data[2]["_active"]=transform_data[3]["_active"]=False
        _, image = run(backend+"_rotated_reflection",backend=backend,fixture=transform_data)
        pixel(image,(0,0,128,128)); pixel(image,(0,0,128,128),800,520)
        pixel(image,(0,0,0,0),850,450)
        exported, image = run(backend+"_export",hover_click(22,"menu-export")+hover_click(26,"menu-export-png"),backend)
        export = Image.open(args.exe.resolve().parent / "out/Working.png").convert("RGBA")
        pixel(export,(0,255,0,255)); pixel(image,(0,127,128,255))

    clicked, _ = run("canvas_pass_through", hover_click(22,"preview-view"))
    assert clicked["selected"]==3
    context, _ = run("canvas_context_pass_through", hover_click(22,"preview-view",button=1))
    assert context["selected"]==3 and "node-delete" in context["controls"]
    assert "node-delete-reference" not in context["controls"]
    for ticks in (1,2,3,4):
        cycled, _ = run("canvas_cycle_"+str(ticks),
            ui.wheel(22,"preview-view",ticks)+hover_click(26,"preview-view"))
        assert cycled["selected"] in (-1,1,2,3)
    empty=copy.deepcopy(data); empty[2]["_active"]=empty[3]["_active"]=False
    blank, _ = run("reference_only_canvas_blank",hover_click(22,"preview-view"),fixture=empty)
    assert blank["selected"]==-1 and len(blank["temporaryReferences"])==1
    tree_selected, _ = run("tree_select_reference",
        hover_click(22,"preview-view")+hover_click(28,"node:-2"))
    assert tree_selected["selected"]==-2
    enabled, _ = run("gizmo", hover_click(19,"preview-view")+hover_click(22,"node:-2")+enable(26))
    assert enabled["moveGizmo"]["visible"] and not enabled["moveGizmo"]["error"]
    for handle, delta in (("x",(35,0)),("y",(0,-28)),("xy",(35,-28))):
        moved, _ = run("gizmo_"+handle, enable(22)+gizmo_drag(enabled,handle,delta,frame=34))
        node=temp(moved)
        assert abs(node["x"]-delta[0]/enabled["zoom"])<1 and abs(node["y"]+delta[1]/enabled["zoom"])<1
        assert moved["selected"]==-2
    hidden, _ = run("hidden_gizmo",enable(22)+hover_click(34,"visibility:-2"))
    assert not hidden["moveGizmo"]["visible"]
    keyboard, _ = run("keyboard_step", key(22,"ctrl+up"))
    assert children(keyboard)==[2,-2,3]
    unselected, _ = run("unselected_reference_drag",hover_click(22,"node:2")+tree_drag(28,-2,2,.1))
    assert children(unselected)==[-2,2,3]
    # Real siblings can be positioned relative to a reference; ordinary child order is persisted normally.
    real, _ = run("real_before_ref",tree_drag(24,3,-2,.1))
    assert children(real)==[2,3,-2]
    real, _ = run("real_after_ref",tree_drag(24,3,-2,.9))
    assert children(real)==[2,-2,3]
    real, _ = run("real_order_changed",tree_drag(24,2,-2,.9),changed=True)
    assert children(real)==[3,-2,2]
    assert real["document"][1]["_children"]==[ui.ref(3),ui.ref(2)]
    stepped, _ = run("ordinary_step_across_reference",hover_click(22,"node:3",button=1)+hover_click(26,"node-move-down"))
    assert children(stepped)==[2,-2,3]
    rejected, _ = run("real_child_rejected",tree_drag(24,3,-2))
    assert children(rejected)==[2,3,-2]
    cycles, _ = run("cycle_rejected",create(22,-2)+tree_drag(40,-2,-3))
    assert temp(cycles)["parent"]==1 and temp(cycles,-3)["parent"]==-2
    deleted, _ = run("parent_deleted",base=hover_click(3,"back")+hover_click(7,"node-arrow:1")+create(11,2),
        actions=hover_click(22,"node:2",button=1)+hover_click(26,"node-delete"),changed=True)
    assert not deleted["temporaryReferences"]
    rotated=copy.deepcopy(data); rotated[2]["_eulerAngles"]["z"]=90
    rotated[2]["_trs"]["array"][7:9]=[2,1]
    transformed, _ = run("transformed_gizmo",enable(22),base=hover_click(3,"back")+hover_click(7,"node-arrow:1")+create(11,2),fixture=rotated)
    moved, _ = run("transformed_drag",enable(22)+gizmo_drag(transformed,"xy",(32,-24),frame=34),
        base=hover_click(3,"back")+hover_click(7,"node-arrow:1")+create(11,2),fixture=rotated)
    assert abs(temp(moved)["x"]-round(24/transformed["zoom"]/2))<.01
    assert abs(temp(moved)["y"]-round(-32/transformed["zoom"]))<.01
    stopped, _ = run("switch_during_drag",enable(22)+gizmo_drag(enabled,"xy",(20,-10),frame=34,release=False)+
        [{"frame":40,"op":"inspect","id":2}])
    assert not stopped["moveGizmo"]["active"]
    other=ui.PREFABS/"Other.prefab";other.write_text(json.dumps(data),encoding="utf-8")
    original=ui.PREFABS/"Working.prefab"
    retained, _ = run("document_roundtrip",[
        {"frame":22,"op":"open","path":str(other)}, {"frame":32,"op":"open","path":str(original)}])
    assert len(retained["temporaryReferences"])==1 and children(retained)==[2,3,-2]
    tabbed, _ = run("workspace_drag_stop",enable(22)+gizmo_drag(enabled,"xy",(20,-10),frame=34,release=False)+[
        {"frame":40,"op":"new-tab","path":str(original)}, {"frame":49,"op":"activate-tab","tab":1}])
    assert not tabbed["moveGizmo"]["active"] and len(tabbed["temporaryReferences"])==1
    isolated, _ = run("workspace_isolation",[{"frame":22,"op":"new-tab","path":str(original)}])
    assert not isolated["temporaryReferences"]
    singular, _ = run("singular_parent",enable(22)+[
        {"frame":32,"op":"set","id":1,"path":"/@scale/x","value":0}],changed=True)
    assert singular["moveGizmo"]["error"] and temp(singular)["x"]==0
    print("All reference scene checks passed.",flush=True)


if __name__=="__main__":
    main()
