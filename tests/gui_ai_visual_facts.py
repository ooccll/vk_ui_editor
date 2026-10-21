"""AI pixel facts, independent masked-render oracle, text and semantic batch regressions."""
import argparse
import copy
import json
import os
from pathlib import Path
import subprocess
from PIL import Image, ImageDraw
from gui_ai_commands import action, command, values
from gui_inspector_edit import node, label, ref

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_visual_facts"
PROJECT = OUT / "project"
PREFABS = PROJECT / "assets/Prefab"
SOURCE = PREFABS / "Visual.prefab"
SPRITE = "30000000-0000-4000-8000-000000000011"
MASK = "30000000-0000-4000-8000-000000000012"
FONT = "30000000-0000-4000-8000-000000000013"
ATLAS = "30000000-0000-4000-8000-000000000014"
ANIMATION = "30000000-0000-4000-8000-000000000015"


def fixture(text=False, mask=True):
    root = node("Root", children=(4, 3)); root["_contentSize"].update(width=400, height=300)
    target = node("Target", parent=4, components=(5,)); target["_contentSize"].update(width=100, height=80)
    other = node("Other", parent=1); other["_contentSize"].update(width=40, height=20); other["_trs"]["array"][0] = 120
    parent = node("Mask", parent=1, children=(2,), components=(8,) if mask else ()); parent["_contentSize"].update(width=60, height=40)
    comp = label(2, "HELLO\nWorld") if text else {"__type__":"cc.Sprite", "node":ref(2), "_enabled":True,
        "_spriteFrame":{"__uuid__":SPRITE}, "_type":0, "_sizeMode":0, "_isTrimmedMode":True}
    return [{"__type__":"cc.Prefab", "data":ref(1)}, root, target, other, parent, comp,
        {"__type__":"cc.LabelOutline", "node":ref(2), "_enabled":True, "_width":4, "_color":{"r":0,"g":0,"b":0,"a":255}},
        {"__type__":"cc.LabelShadow", "node":ref(2), "_enabled":True, "_offset":{"x":12,"y":-8}, "_blur":2, "_color":{"r":0,"g":0,"b":0,"a":255}},
        {"__type__":"cc.Mask", "node":ref(4), "_enabled":mask, "_type":0, "_N$inverted":False}]


def query(frame=7, id=2, kinds=None, include=None):
    p = {"select":{"all":[{"field":"id","op":"exact","value":id}]}, "include":include or ["bounds","textMetrics"]}
    if kinds: p["bounds"] = {"kinds":kinds}
    return command(frame, "node.query", p)


def measure(frame=7, **extra):
    return command(frame,"measure.get",{"a":{"id":2},"b":{"id":3},**extra})


def main():
    parser=argparse.ArgumentParser();parser.add_argument("--exe",type=Path,default=ROOT/"gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--status-only",action="store_true",help="Run only exceptional probe status checks")
    args=parser.parse_args()
    PREFABS.mkdir(parents=True,exist_ok=True)
    textures=PROJECT/"assets/Texture";textures.mkdir(parents=True,exist_ok=True)
    for name,uuid in (("Sprite",SPRITE),("Mask",MASK)):
        image=Image.new("RGBA",(100,80));draw=ImageDraw.Draw(image)
        if name=="Sprite":draw.rectangle((10,12,89,67),fill=(50,150,230,255))
        else:draw.ellipse((5,5,94,74),fill=(255,255,255,255));draw.rectangle((45,0,55,79),fill=(0,0,0,0))
        path=textures/(name+".png");image.save(path)
        path.with_suffix(".png.meta").write_text(json.dumps({"uuid":name,"importer":"texture","subMetas":{name:{"uuid":uuid,
            "rawTextureUuid":name,"width":100,"height":80,"rawWidth":100,"rawHeight":80,"trimX":0,"trimY":0,"offsetX":0,"offsetY":0}}}),encoding="utf-8")
    fonts=PROJECT/"assets/Fonts";fonts.mkdir(parents=True,exist_ok=True)
    Image.new("RGBA",(32,16),(255,255,255,255)).save(fonts/"Test.png")
    (fonts/"Test.fnt").write_text('info face="Test" size=16\ncommon lineHeight=20 base=16 scaleW=32 scaleH=16 pages=1 packed=0\npage id=0 file="Test.png"\nchars count=1\nchar id=65 x=0 y=0 width=8 height=12 xoffset=0 yoffset=0 xadvance=8 page=0 chnl=15\n',encoding="utf-8")
    (fonts/"Test.fnt.meta").write_text(json.dumps({"uuid":FONT,"importer":"bitmap-font"}),encoding="utf-8")
    atlas=PROJECT/"assets/UIAtlas";atlas.mkdir(parents=True,exist_ok=True)
    Image.new("RGBA",(64,32),(200,100,40,255)).save(atlas/"Rich.png")
    (atlas/"Rich.plist.meta").write_text(json.dumps({"uuid":ATLAS,"subMetas":{"icon.png":{
        "uuid":"rich-image-frame","trimX":0,"trimY":0,"width":64,"height":32,"rawWidth":64,"rawHeight":32,
        "offsetX":0,"offsetY":0,"rotated":False}}}),encoding="utf-8")
    anim=PROJECT/"assets/Animation";anim.mkdir(parents=True,exist_ok=True)
    (anim/"Size.anim").write_text(json.dumps({"__type__":"cc.AnimationClip","_name":"Size","_duration":1,"sample":60,"speed":1,"wrapMode":1,
        "curveData":{"paths":{"Mask/Target":{"props":{"contentSize":[{"frame":0,"value":{"width":60,"height":30}},{"frame":1,"value":{"width":60,"height":30}}]}}}},"events":[]}),encoding="utf-8")
    (anim/"Size.anim.meta").write_text(json.dumps({"uuid":ANIMATION,"importer":"animation-clip"}),encoding="utf-8")
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"]="1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"]=str(OUT/"clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"]=str(OUT/"bridge")

    def run(name,data,actions,dirty=False):
        SOURCE.write_text(json.dumps(data,ensure_ascii=False),encoding="utf-8");original=SOURCE.read_bytes()
        actions=[action(3,"hover",target="tab:1"),action(4,"ai-test-begin")]+actions
        script=OUT/(name+"_script.json");report=OUT/(name+".json")
        script.write_text(json.dumps(actions,ensure_ascii=False),encoding="utf-8")
        p=subprocess.run([str(args.exe),"--no-state","--no-auto-index","--ui-scale","1","--prefab-root",str(PREFABS),"--open",str(SOURCE),"--inspect-node","1",
            "--shot",str(OUT/(name+".png")),"--shot-frames",str(max(x["frame"] for x in actions)+6),"--edit-script",str(script),"--edit-report",str(report)],
            cwd=ROOT,capture_output=True,timeout=90)
        assert p.returncode==0,(name,p.stdout.decode("utf-8",errors="replace"),p.stderr.decode("utf-8",errors="replace"))
        r=json.loads(report.read_text(encoding="utf-8"));assert not [e for e in r["events"] if e["error"]],(name,r["events"])
        assert SOURCE.read_bytes()==original and r["dirty"]==dirty,name
        print("RUN",name,flush=True);return r,values(r)

    def bounds(result,kind="image",clip="clipped"):
        assert result["ok"],result
        return result["nodes"][0]["bounds"]["kinds"][kind][clip]

    for name in ("missing_mask_resource","sampling_limit","transparent_or_below_threshold"):
        data=fixture()
        if name=="missing_mask_resource":data[8].update(_type=2,_spriteFrame={"__uuid__":"missing-mask"})
        elif name=="sampling_limit":data[2]["_active"]=False;data[2]["_contentSize"].update(width=6000,height=6000)
        else:data[4]["_opacity"]=10
        r,rs=run(name,data,[query(kinds=["image"])])
        item=bounds(rs[0]);assert not item["available"] and item["reason"]==name,item
        if name=="missing_mask_resource":
            assert bounds(rs[0],clip="unclipped")["available"] and not rs[0]["nodes"][0]["bounds"]["kinds"]["image"]["clipping"]["known"]
    if args.status_only:
        print("All exceptional probe status checks passed.",flush=True)
        return

    data=fixture(mask=False);data[2]["_components"]=[ref(5),ref(9)]
    text=label(2,"A");text["_N$overflow"]=1;text["_N$horizontalAlign"]=0
    data.append(text)
    r,rs=run("separate_layers_on_same_node",data,[query(),action(7,"bounds-pixel-oracle",node=2,kind="image")])
    oracle=next(e for e in r["events"] if e["op"]=="bounds-pixel-oracle")
    assert bounds(rs[0])["bounds"]==oracle["bounds"] and bounds(rs[0])["pixelCount"]==oracle["pixelCount"]
    assert bounds(rs[0],"textVisual")["bounds"]["left"]<bounds(rs[0])["bounds"]["left"]

    for name,kind,inverted in (("rectangle",0,False),("ellipse",1,False),("image_mask",2,False),("inverted_hole",0,True)):
        data=fixture();data[8].update(_type=kind);data[8]["_N$inverted"]=inverted
        if kind==2:data[8]["_spriteFrame"]={"__uuid__":MASK}
        if inverted:data[4]["_contentSize"].update(width=30,height=20)
        r,rs=run(name,data,[action(7,"preview-checkpoint"),query(kinds=["image"]),action(7,"bounds-pixel-oracle",node=2,kind="image"),
            query(kinds=["image"]),action(7,"preview-checkpoint")])
        actual=bounds(rs[0]);oracle=next(e for e in r["events"] if e["op"]=="bounds-pixel-oracle")
        assert actual["bounds"]==oracle["bounds"] and actual["pixelCount"]==oracle["pixelCount"],(actual,oracle)
        assert rs[0]["nodes"]==rs[1]["nodes"] and rs[0]["frameSerial"]==rs[1]["frameSerial"]
        raw=bounds(rs[0],clip="unclipped");assert raw["pixelCount"]>actual["pixelCount"]
        clipping=rs[0]["nodes"][0]["bounds"]["kinds"]["image"]["clipping"];assert clipping["known"] and clipping["changed"]
        if inverted:assert raw["bounds"]==actual["bounds"],"interior clipping must be detected even if bounds are unchanged"
        checkpoints=[e for e in r["events"] if e["op"]=="preview-checkpoint"]
        assert checkpoints[0]["imageHash"]==checkpoints[1]["imageHash"] and not r["canUndo"]

    data=fixture();data[1]["_components"]=[ref(9)];data.append({"__type__":"cc.Mask","node":ref(1),"_type":1,"_enabled":True})
    data[4]["_eulerAngles"]["z"]=25;data[4]["_trs"]["array"][7:9]=[1.2,0.8]
    r,rs=run("nested_rotated_scaled",data,[query(kinds=["image"]),action(7,"bounds-pixel-oracle",node=2,kind="image")])
    oracle=next(e for e in r["events"] if e["op"]=="bounds-pixel-oracle");assert bounds(rs[0])["bounds"]==oracle["bounds"]
    assert bounds(rs[0])["pixelCount"]==oracle["pixelCount"]

    data=fixture(text=True,mask=False);data[2]["_components"]=[ref(5),ref(6),ref(7)];data[5]["_styleFlags"]=4
    r,rs=run("text_ink_and_effects",data,[query(),action(7,"bounds-pixel-oracle",node=2,kind="textVisual"),
        measure(aBounds={"kind":"textInk"},bBounds={"kind":"control"}),command(7,"view.get"),query(),command(7,"view.get")])
    ink=bounds(rs[0],"textInk","unclipped");visual=bounds(rs[0],"textVisual","unclipped")
    assert ink["available"] and visual["available"] and ink["pixelCount"]<visual["pixelCount"],rs[0]
    assert ink["bounds"]!=visual["bounds"]
    metric=rs[0]["nodes"][0]["textMetrics"]["components"][0];assert metric["lineCount"]==2 and metric["actualFontSize"]==24
    assert rs[1]["measurement"]["semantic"]["available"] and rs[2]["state"]==rs[4]["state"]
    oracle=next(e for e in r["events"] if e["op"]=="bounds-pixel-oracle");assert bounds(rs[0],"textVisual")["bounds"]==oracle["bounds"]

    data=fixture(text=True,mask=False);data[2]["_contentSize"].update(width=50,height=20);data[5].update(_enableWrapText=False)
    data[5]["_N$overflow"]=1
    r,rs=run("text_clamp_and_shrink",data,[query(),command(9,"property.apply",{"operations":[{"op":"set_property","object":{"id":5},"path":"/_N$overflow","value":2}]}),query(9)],dirty=True)
    assert rs[0]["nodes"][0]["bounds"]["kinds"]["textVisual"]["clipping"]["changed"]
    assert rs[0]["nodes"][0]["textMetrics"]["components"][0]["overflow"]["y"]>0
    assert rs[2]["nodes"][0]["textMetrics"]["components"][0]["actualFontSize"]<24

    data=fixture(text=True,mask=False);data[5]["_N$file"]={"__uuid__":FONT};data[5]["_isSystemFontUsed"]=False
    data[5]["_N$string"]="AAAAAA\nAA";data[5]["_fontSize"]=16;data[5]["_N$overflow"]=1;data[5]["_enableWrapText"]=False
    data[2]["_contentSize"].update(width=30,height=20)
    r,rs=run("bmfont",data,[query(),action(7,"bounds-pixel-oracle",node=2,kind="textVisual")])
    metric=rs[0]["nodes"][0]["textMetrics"]["components"][0];assert metric["lineCount"]==2 and metric["actualFontSize"]==16,metric
    assert rs[0]["nodes"][0]["bounds"]["kinds"]["textVisual"]["clipping"]["changed"]
    oracle=next(e for e in r["events"] if e["op"]=="bounds-pixel-oracle");assert bounds(rs[0],"textVisual")["bounds"]==oracle["bounds"]

    data=fixture(text=True,mask=False);data[5]={"__type__":"cc.RichText","node":ref(2),"_enabled":True,"_N$string":"<size=20>A</size><size=32><outline color=#ff0000 width=4><u>B</u></outline></size>","_fontSize":24,"_lineHeight":40,"_maxWidth":200,"_horizontalAlign":0,"_font":None}
    r,rs=run("richtext_multiple_sizes",data,[query()])
    metric=rs[0]["nodes"][0]["textMetrics"]["components"][0];assert metric["actualFontSizes"]==[20,32] and metric["actualFontSize"] is None,metric
    assert bounds(rs[0],"textInk")["pixelCount"]<bounds(rs[0],"textVisual")["pixelCount"]

    data[5]["_N$string"]='<size=20>A</size><img src="icon" width=64 height=32/><size=32>B</size>'
    data[5]["_N$imageAtlas"]={"__uuid__":ATLAS}
    r,rs=run("richtext_inline_image",data,[query(),action(7,"bounds-pixel-oracle",node=2,kind="textVisual",renderer="gpu"),action(7,"bounds-pixel-oracle",node=2,kind="textInk")])
    assert bounds(rs[0],"textVisual")["pixelCount"]>bounds(rs[0],"textInk")["pixelCount"]+1000
    oracles=[e for e in r["events"] if e["op"]=="bounds-pixel-oracle"]
    for kind,oracle in zip(("textVisual","textInk"),oracles):assert bounds(rs[0],kind)["bounds"]==oracle["bounds"]

    data=fixture();pair={"a":{"id":2},"b":{"id":3},"aBounds":{"kind":"image","clip":"clipped"}}
    invalid=copy.deepcopy(pair);invalid["b"]={"id":3,"token":1}
    fallback=copy.deepcopy(pair);fallback["bBounds"]={"kind":"textInk","fallback":"control"}
    absent=copy.deepcopy(pair);absent["bBounds"]={"kind":"textInk"}
    r,rs=run("batch_fallback_and_freshness",data,[command(7,"measure.get",{"pairs":[pair,invalid,absent,fallback,pair]}),
        command(9,"property.apply",{"operations":[{"op":"set_property","object":{"id":3},"path":"/@position/x","value":160}]}),
        measure(9,aBounds={"kind":"image","clip":"clipped"}),query(9,kinds=["image"])],dirty=True)
    batch=rs[0]["measurements"];assert [x["ok"] for x in batch]==[True,False,True,True,True],batch
    assert batch[0]["measurement"]==batch[4]["measurement"]
    assert batch[1]["error"]["code"]=="stale_object"
    assert not batch[2]["measurement"]["semantic"]["available"] and batch[2]["measurement"]["semantic"]["metrics"] is None
    assert batch[3]["measurement"]["semantic"]["b"]["fallbackUsed"]
    assert rs[2]["measurement"]["semantic"]["metrics"]["gap"]["x"]==batch[0]["measurement"]["semantic"]["metrics"]["gap"]["x"]+40

    for name in ("hidden","empty","missing_resource","fully_clipped"):
        data=fixture(text=name=="empty")
        if name=="hidden":data[4]["_active"]=False
        elif name=="empty":data[5]["_N$string"]=""
        elif name=="missing_resource":data[5]["_spriteFrame"]["__uuid__"]="missing"
        elif name=="fully_clipped":data[2]["_trs"]["array"][0]=200
        r,rs=run(name,data,[query(kinds=["textVisual" if name=="empty" else "image"])])
        item=bounds(rs[0],"textVisual" if name=="empty" else "image")
        assert not item["available"],item
        assert item["reason"]=={"empty":"empty_content"}.get(name,name),item

    data=fixture(mask=False)
    r,rs=run("lazy_facts_and_invalidation",data,[action(7,"preview-checkpoint"),query(include=["text"]),action(7,"preview-checkpoint"),query(kinds=["image"]),
        command(9,"view.set",{"zoom":1.7,"panX":31,"panY":-20}),query(9,kinds=["image"]),
        action(11,"workspace-load-invalidate"),query(11,kinds=["image"])])
    points=[e for e in r["events"] if e["op"]=="preview-checkpoint"]
    assert points[0]["boundFactsNodes"]==points[1]["boundFactsNodes"]==0
    assert points[0]["synchronousRenders"]==points[1]["synchronousRenders"]
    assert bounds(rs[1])==bounds(rs[3])==bounds(rs[4]) and rs[1]["frameSerial"]<rs[4]["frameSerial"]

    data=fixture();r,rs=run("mask_edit_same_frame",data,[query(kinds=["image"]),command(9,"property.apply",{"operations":[
        {"op":"set_property","object":{"id":8},"path":"/_type","value":1}]}),query(9,kinds=["image"])],dirty=True)
    assert bounds(rs[2])["pixelCount"]<bounds(rs[0])["pixelCount"] and rs[2]["revision"]>rs[0]["revision"]

    data=fixture(mask=False);data[1]["_components"]=[ref(9)]
    data.append({"__type__":"cc.Animation","node":ref(1),"_enabled":True,"_clips":[{"__uuid__":ANIMATION}],"_defaultClip":{"__uuid__":ANIMATION},"playOnLoad":False})
    r,rs=run("animation_frame_and_playback",data,[query(kinds=["image"]),command(9,"animation.control",{"clip":ANIMATION,"action":"seek","time":0.5}),
        action(9,"preview-checkpoint"),query(9,kinds=["image"]),action(9,"preview-checkpoint")])
    points=[e for e in r["events"] if e["op"]=="preview-checkpoint"]
    assert points[0]["animationTime"]==points[1]["animationTime"]==0.5 and not points[1]["animationPlaying"]
    assert bounds(rs[0])["bounds"]["width"]>bounds(rs[2])["bounds"]["width"]

    r,rs=run("reference_view_isolation",fixture(),[command(7,"reference.create",{"parent":{"id":1},"path":str(textures/"Sprite.png")}),
        query(9,id=-2,kinds=["image"]),action(11,"new-tab",path=str(SOURCE)),action(14,"wait-workspace-ready",tab=2),
        command(16,"node.query",{"select":{"all":[{"field":"kind","op":"exact","value":"referenceImage"}]},"include":["bounds"]},documentTab=2,envelope={"workspaceId":2}),
        command(18,"node.query",{"select":{"all":[{"field":"kind","op":"exact","value":"referenceImage"}]},"include":["bounds"]},documentTab=1,envelope={"workspaceId":1})])
    assert bounds(rs[1])["available"] and rs[2]["nodes"]==[] and rs[3]["nodes"][0]["id"]==-2

    print("All AI visual facts checks passed.",flush=True)


if __name__=="__main__":main()
