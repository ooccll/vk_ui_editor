"""Compare AI text facts to actual GPU preview exports, not the CPU probe oracle."""
import argparse
import copy
import json
import math
import os
from pathlib import Path
import subprocess
from PIL import Image
from gui_ai_commands import action, command, values
from gui_inspector_edit import node, label, ref

ROOT=Path(__file__).resolve().parents[1]
OUT=ROOT/"tests/out/gui_ai_text_facts_regressions"
PROJECT=OUT/"project"
PREFABS=PROJECT/"assets/Prefab"
FONT="60000000-0000-4000-8000-000000000001"
ATLAS="60000000-0000-4000-8000-000000000002"
TEXT_BACKEND="freetype"


def fixture():
    root=node("Root",children=(2,));root["_contentSize"].update(width=400,height=300)
    target=node("Target",parent=1,components=(3,));target["_contentSize"].update(width=100,height=80)
    text=label(2,"AAA");text.update(_isSystemFontUsed=False,_fontSize=16,_enableWrapText=False)
    text["_N$file"]={"__uuid__":FONT};text["_N$overflow"]=1
    return [{"__type__":"cc.Prefab","data":ref(1)},root,target,text]


def rotate(n,degrees):
    n["_eulerAngles"]["z"]=degrees
    n["_trs"]["array"][5:7]=[math.sin(math.radians(degrees)/2),math.cos(math.radians(degrees)/2)]


def setup():
    PREFABS.mkdir(parents=True,exist_ok=True)
    fonts=PROJECT/"assets/Fonts";fonts.mkdir(parents=True,exist_ok=True)
    Image.new("RGBA",(32,16),(255,255,255,255)).save(fonts/"Test.png")
    (fonts/"Test.fnt").write_text('info face="Test" size=16\ncommon lineHeight=20 base=16 scaleW=32 scaleH=16 pages=1 packed=0\npage id=0 file="Test.png"\nchars count=1\nchar id=65 x=0 y=0 width=8 height=12 xoffset=0 yoffset=0 xadvance=8 page=0 chnl=15\n',encoding="utf-8")
    (fonts/"Test.fnt.meta").write_text(json.dumps({"uuid":FONT,"importer":"bitmap-font"}),encoding="utf-8")
    atlas=PROJECT/"assets/UIAtlas";atlas.mkdir(parents=True,exist_ok=True)
    Image.new("RGBA",(32,16),(200,100,40,255)).save(atlas/"Inline.png")
    (atlas/"Inline.plist.meta").write_text(json.dumps({"uuid":ATLAS,"subMetas":{"icon.png":{
        "uuid":"regression-inline-frame","trimX":0,"trimY":0,"width":32,"height":16,"rawWidth":32,"rawHeight":16,"offsetX":0,"offsetY":0,"rotated":False}}}),encoding="utf-8")
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"]="1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"]=str(OUT/"clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"]=str(OUT/"bridge")


def run(exe,name,data,renderer="gpu",compare_ink=True):
    source=PREFABS/(name+".prefab");source.write_text(json.dumps(data,ensure_ascii=False),encoding="utf-8");original=source.read_bytes()
    script=OUT/(name+"_script.json");report=OUT/(name+".json")
    before=PROJECT/(name+"_before.png");after=PROJECT/(name+"_after.png")
    actions=[action(3,"hover",target="tab:1"),action(4,"ai-prompt",text="导出预览截图并检查文字边界"),action(5,"ai-test-begin"),
        command(7,"view.set",{"background":False}),command(9,"export.screenshot",{"path":str(before)}),action(9,"preview-checkpoint"),
        command(10,"node.query",{"select":{"all":[{"field":"id","op":"exact","value":2}]},"include":["bounds","textMetrics","layout"]}),
        command(10,"measure.get",{"a":{"id":1},"b":{"id":2},"bBounds":{"kind":"textVisual","clip":"clipped"}}),
        command(10,"node.query",{"select":{"all":[{"field":"id","op":"exact","value":2}]},"spatial":{
            "reference":{"rect":{"left":0,"top":0,"width":1600,"height":900}},"candidateBounds":{"kind":"textVisual","clip":"clipped"},"mode":"pixels","relations":["inside"]}}),
        command(10,"measure.get",{"a":{"id":1},"b":{"id":2}}),
        command(11,"export.screenshot",{"path":str(after)}),action(11,"preview-checkpoint")]
    script.write_text(json.dumps(actions,ensure_ascii=False),encoding="utf-8")
    p=subprocess.run([str(exe),"--no-state","--no-auto-index","--preview-renderer",renderer,"--preview-text-backend",TEXT_BACKEND,"--ui-scale","1","--prefab-root",str(PREFABS),"--open",str(source),"--inspect-node","1",
        "--shot",str(OUT/(name+"_ui.png")),"--shot-frames","18","--edit-script",str(script),"--edit-report",str(report)],cwd=ROOT,capture_output=True,timeout=90)
    assert p.returncode==0,(name,p.stdout.decode("utf-8",errors="replace"),p.stderr.decode("utf-8",errors="replace"))
    r=json.loads(report.read_text(encoding="utf-8"));rs=values(r)
    assert not [e for e in r["events"] if e["error"]],r["events"]
    assert all(v["ok"] for v in rs),rs
    assert source.read_bytes()==original and not r["dirty"] and not r["canUndo"]
    points=[e for e in r["events"] if e["op"]=="preview-checkpoint"]
    assert all(p["renderer"]==renderer for p in points),points
    assert before.read_bytes()==after.read_bytes(),"query changed actual preview"
    alpha=Image.open(after).convert("RGBA").getchannel("A");binary=alpha.point(lambda x:255 if x>=32 else 0)
    box=binary.getbbox();count=binary.histogram()[255]
    actual=None if box is None else dict(left=box[0],top=box[1],right=box[2],bottom=box[3],width=box[2]-box[0],height=box[3]-box[1])
    facts=rs[2]["nodes"][0]
    for kind in (("textInk","textVisual","visual") if compare_ink else ("textVisual","visual")):
        value=facts["bounds"]["kinds"][kind]["clipped"]
        assert value["available"]==(actual is not None),(name,kind,value,actual)
        if actual is not None:assert value["bounds"]==actual,(name,kind,value,actual)
    if actual is not None:
        assert rs[3]["measurement"]["semantic"]["b"]["bounds"]==actual
        assert rs[4]["nodes"][0]["spatial"]["resolvedBounds"]==actual
        assert abs(rs[4]["nodes"][0]["spatial"]["relations"]["pixels"]["candidate"]-count)<=2,(name,"pixel count",count,rs[4])
        if name.startswith("bm_") and name!="bm_mask":assert rs[5]["measurement"]["hoveredVisual"]==actual
    else:
        assert not rs[3]["measurement"]["semantic"]["available"] and rs[4]["nodes"]==[] and rs[4]["complete"]
        if renderer=="gpu":assert not rs[5]["measurement"]["visualStatus"]["b"]["available"]
    print("PASS",name,actual,flush=True)
    return facts,alpha


def bitmap_cases(exe):
    for name in ("bm_normal","bm_scale2","bm_rotate90","bm_parent_matrix","bm_reflected","bm_shrink","bm_mask"):
        data=fixture()
        if name=="bm_scale2":data[2]["_trs"]["array"][7:9]=[2,2]
        if name=="bm_rotate90":rotate(data[2],90)
        if name=="bm_parent_matrix":
            data[1]["_trs"]["array"][7:9]=[1.7,.6];rotate(data[1],25);rotate(data[2],-35);data[2]["_trs"]["array"][:2]=[.25,.125]
        if name=="bm_reflected":data[1]["_trs"]["array"][7:9]=[-1.5,2];rotate(data[2],90)
        if name=="bm_shrink":data[2]["_contentSize"].update(width=30,height=20);data[3]["_N$overflow"]=2;data[3]["_N$string"]="AAAAAA";data[2]["_trs"]["array"][7:9]=[2,2]
        if name=="bm_mask":
            data[1]["_contentSize"].update(width=35,height=18);data[1]["_components"]=[ref(4)];data[2]["_trs"]["array"][7:9]=[2,2]
            data.append({"__type__":"cc.Mask","node":ref(1),"_enabled":True,"_type":0})
        run(exe,name,data)
    data=fixture();data[2]["_trs"]["array"][7:9]=[2,2]
    run(exe,"bm_cpu_scale2",data,renderer="cpu")


def alpha_cases(exe):
    for kind in ("label","bm","rich"):
        for opacity,color in ((128,50),(128,128)):
            data=fixture()
            if kind=="label":data[3]=label(2,"ABCDE");data[3]["_N$overflow"]=1
            if kind=="rich":data[3]={"__type__":"cc.RichText","node":ref(2),"_enabled":True,"_N$string":"ABCDE","_fontSize":24,"_lineHeight":30,"_maxWidth":160,"_horizontalAlign":0,"_font":None}
            data[2]["_opacity"]=opacity;data[2]["_color"]["a"]=color
            _,alpha=run(exe,f"alpha_{kind}_{opacity}_{color}",data)
            assert alpha.getextrema()[1]==(25 if color==50 else 64)
    for parent in (128,64):
        data=fixture();data[3]=label(2,"ABCDE");data[3]["_N$overflow"]=1
        data[1]["_opacity"]=parent;data[2]["_opacity"]=128;data[2]["_color"]["a"]=128
        run(exe,f"alpha_parent_{parent}",data)
    data=fixture();data[3]=label(2,"ABCDE");data[3]["_N$overflow"]=1;data[3]["_N$cacheMode"]=2
    data[2]["_opacity"]=128;data[2]["_color"]["a"]=50
    run(exe,"alpha_cache_mode_2",data)
    data[3]["_N$cacheMode"]=0
    run(exe,"alpha_cpu_cache_mode_0",data,renderer="cpu")
    data[2]["_opacity"]=200;data[2]["_color"]["a"]=128;data[2]["_components"]+=[ref(4),ref(5)];data[3]["_styleFlags"]=4
    data.extend([{"__type__":"cc.LabelOutline","node":ref(2),"_enabled":True,"_width":3,"_color":{"r":0,"g":0,"b":0,"a":255}},
        {"__type__":"cc.LabelShadow","node":ref(2),"_enabled":True,"_offset":{"x":6,"y":-4},"_blur":2,"_color":{"r":0,"g":0,"b":0,"a":255}}])
    run(exe,"alpha_text_effects",data,compare_ink=False)
    data=fixture();data[1]["_opacity"]=128;data[2]["_opacity"]=128;data[2]["_color"]["a"]=50
    data[3]={"__type__":"cc.RichText","node":ref(2),"_enabled":True,"_N$string":'A<img src="icon" width=32 height=16/>B',
        "_fontSize":24,"_lineHeight":30,"_maxWidth":160,"_horizontalAlign":0,"_N$imageAtlas":{"__uuid__":ATLAS},"_font":None}
    facts,alpha=run(exe,"alpha_rich_inline_image",data,compare_ink=False)
    assert alpha.getextrema()[1]==64 and not facts["bounds"]["kinds"]["textInk"]["clipped"]["available"]


def overflow_cases(exe):
    for name,text,max_width in (("wide_glyph",'<size=80>W</size>',10),("fits",'Hi',160),
                                ("auto_width",'Hi',0),("multiline",'Hi<br/><size=80>W</size>',10),
                                ("wide_image",'<img src="icon" width="120" height="16"/>',10)):
        data=fixture()
        data[3]={"__type__":"cc.RichText","node":ref(2),"_enabled":True,"_N$string":text,
            "_fontSize":24,"_lineHeight":100,"_maxWidth":max_width,"_horizontalAlign":0,"_N$imageAtlas":{"__uuid__":ATLAS},"_font":None}
        facts,_=run(exe,"overflow_"+name,data,compare_ink=name!="wide_image")
        metric=facts["textMetrics"]["components"][0]
        assert metric["available"] and "layoutBoxSize" in metric,metric
        if name in ("wide_glyph","multiline"):
            assert metric["layoutBoxSize"]["width"]==10 and metric["nodeSize"]["width"]==10
            assert metric["layoutSize"]["width"]>60 and metric["overflow"]["x"]>50,metric
        elif name=="wide_image":
            assert metric["layoutSize"]["width"]==120 and metric["overflow"]["x"]==110,metric
        else:
            assert metric["overflow"]["x"]==0,metric
            if name=="fits":assert metric["layoutSize"]["width"]<metric["layoutBoxSize"]["width"]==160
            else:assert metric["layoutSize"]["width"]==metric["layoutBoxSize"]["width"]
        print("METRICS",name,metric["layoutSize"],metric["layoutBoxSize"],metric["overflow"],flush=True)


def mask_segment_cases(exe):
    for segments,inverted in ((4,False),(6,False),(10,False),(64,False),(4,True)):
        data=fixture()
        data[3].update({"_N$string":"WWWW", "_fontSize":70, "_lineHeight":80,
                        "_N$file":None,"_isSystemFontUsed":True,"_N$fontFamily":"Arial"})
        data[2]["_components"].append(ref(4))
        data.append({"__type__":"cc.Mask","node":ref(2),"_enabled":True,"_type":1,
                     "_segments":segments,"_N$inverted":inverted})
        run(exe,f"polygon_{segments}_{inverted}",data)


def main():
    global TEXT_BACKEND
    parser=argparse.ArgumentParser();parser.add_argument("--exe",type=Path,default=ROOT/"gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--text-backend",choices=("freetype","native","skia","cocos"),default="freetype")
    parser.add_argument("--group",choices=("all","bitmap","alpha","overflow","masks"),default="all")
    args=parser.parse_args();TEXT_BACKEND=args.text_backend;setup()
    if TEXT_BACKEND in ("skia","cocos"):
        os.environ["PREFAB_PREVIEW_SKIA_DLL"]=str(ROOT/"third_party/skia/libSkiaSharp.dll")
    if args.group in ("all","bitmap"):bitmap_cases(args.exe)
    if args.group in ("all","alpha"):alpha_cases(args.exe)
    if args.group in ("all","overflow"):overflow_cases(args.exe)
    if args.group in ("all","masks"):mask_segment_cases(args.exe)
    print("All requested text fact regressions passed.",flush=True)


if __name__=="__main__":main()
