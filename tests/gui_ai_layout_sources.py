"""Static source capture through real GUI layouts; animation remains outside the trace."""
import argparse
import json
import os
from pathlib import Path
import subprocess

from PIL import Image
from gui_ai_commands import action, command, tool, values
from gui_ai_node_query import query, selected, edit
from gui_inspector_edit import node, label, ref, fixture as inspector_fixture

ROOT=Path(__file__).resolve().parents[1]
OUT=ROOT/"tests/out/gui_ai_layout_sources"
PROJECT=OUT/"project"
PREFABS=PROJECT/"assets/Prefab"
SOURCE=PREFABS/"Sources.prefab"
OTHER=PREFABS/"Other.prefab"
SPRITE="20000000-0000-4000-8000-000000000020"
FONT="aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa"
CLIP="aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee"


def fixture():
    root=node("Root",children=(2,));root["_contentSize"].update(width=400,height=200)
    child=node("Child",parent=1,components=(3,));child["_contentSize"].update(width=100,height=40)
    child["_trs"]["array"][:2]=[7,9]
    widget=inspector_fixture()[3];widget.update(node=ref(2),_alignFlags=40,_left=20,_right=30)
    return [{"__type__":"cc.Prefab","data":ref(1)},root,child,widget]


def sources(frame,node_id=2,include_layout=True,**kwargs):
    return query(frame,selected(node_id,include=["layoutSources","positionControl"]+(["layout"] if include_layout else [])),**kwargs)


def main():
    parser=argparse.ArgumentParser();parser.add_argument("--exe",type=Path,default=ROOT/"gui_imgui/build/vk_ui_editor_debug.exe");args=parser.parse_args()
    PREFABS.mkdir(parents=True,exist_ok=True)
    texture=PROJECT/"assets/Texture/Test.png";texture.parent.mkdir(parents=True,exist_ok=True)
    Image.new("RGBA",(100,80),(40,170,230,255)).save(texture)
    texture.with_suffix(".png.meta").write_text(json.dumps({"uuid":"sources-texture","importer":"texture","subMetas":{"Test":{
        "uuid":SPRITE,"rawTextureUuid":"sources-texture","width":80,"height":56,"rawWidth":100,"rawHeight":80,
        "trimX":10,"trimY":12,"offsetX":0,"offsetY":0}}}),encoding="utf-8")
    fonts=PROJECT/"assets/Fonts";fonts.mkdir(parents=True,exist_ok=True)
    Image.new("RGBA",(32,16),(255,255,255,255)).save(fonts/"Test.png")
    (fonts/"Test.fnt").write_text('info face="Test" size=16\ncommon lineHeight=20 base=16 scaleW=32 scaleH=16 pages=1 packed=0\npage id=0 file="Test.png"\nchars count=1\nchar id=65 x=0 y=0 width=8 height=12 xoffset=0 yoffset=0 xadvance=8 page=0 chnl=15\n',encoding="utf-8")
    (fonts/"Test.fnt.meta").write_text(json.dumps({"uuid":FONT,"importer":"bitmap-font"}),encoding="utf-8")
    animations=PROJECT/"assets/Animation";animations.mkdir(parents=True,exist_ok=True)
    (animations/"Size.anim").write_text(json.dumps({"__type__":"cc.AnimationClip","_name":"Size","_duration":1,"sample":60,"speed":1,"wrapMode":1,
        "curveData":{"paths":{"Child":{"props":{"contentSize":[{"frame":0,"value":{"width":500,"height":60}},{"frame":1,"value":{"width":500,"height":60}}]}}}},"events":[]}),encoding="utf-8")
    (animations/"Size.anim.meta").write_text(json.dumps({"uuid":CLIP,"importer":"animation-clip"}),encoding="utf-8")
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"]="1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"]=str(OUT/"clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"]=str(OUT/"bridge")

    def run(name,actions,data=None,dirty=False):
        data=fixture() if data is None else data
        SOURCE.write_text(json.dumps(data,ensure_ascii=False),encoding="utf-8")
        other=fixture();other[3]["_left"]=40
        OTHER.write_text(json.dumps(other,ensure_ascii=False),encoding="utf-8")
        original=SOURCE.read_bytes();other_original=OTHER.read_bytes()
        script=OUT/(name+"_script.json");report=OUT/(name+".json")
        parity=not any(a["op"]=="preview-checkpoint" for a in actions)
        if parity:
            expanded=[];wrapped=False
            for a in actions:
                is_sources=a.get("args",{}).get("command")=="node.query" and "layoutSources" in a.get("args",{}).get("parameters",{}).get("include",[])
                if is_sources and not wrapped:
                    expanded.extend([action(a["frame"],"preview-checkpoint"),a,action(a["frame"],"preview-checkpoint")]);wrapped=True
                else:expanded.append(a)
            actions=expanded
        actions=[action(3,"hover",target="tab:1"),action(4,"ai-test-begin")]+actions
        script.write_text(json.dumps(actions,ensure_ascii=False),encoding="utf-8")
        p=subprocess.run([str(args.exe),"--no-state","--no-auto-index","--ui-scale","1","--prefab-root",str(PREFABS),"--open",str(SOURCE),"--inspect-node","1",
            "--shot",str(OUT/(name+".png")),"--shot-frames",str(max(a["frame"] for a in actions)+6),"--edit-script",str(script),"--edit-report",str(report)],cwd=ROOT,capture_output=True,timeout=90)
        assert p.returncode==0,(name,p.stdout.decode("utf-8",errors="replace"))
        r=json.loads(report.read_text(encoding="utf-8"));assert not [e for e in r["events"] if e["error"]],r["events"]
        assert SOURCE.read_bytes()==original and OTHER.read_bytes()==other_original and r["dirty"]==dirty,name
        if parity:
            points=[e for e in r["events"] if e["op"]=="preview-checkpoint"]
            assert points[0]["imageHash"]==points[1]["imageHash"],name+": source capture changed pixels"
        print("PASS",name,flush=True);return r,values(r)

    r,rs=run("capture_parity_cache_and_advisory",[action(7,"preview-checkpoint"),query(7,selected(2,include=["positionControl"])),
        action(7,"preview-checkpoint"),command(7,"view.get"),sources(7),sources(7),command(7,"view.get"),action(7,"preview-checkpoint"),
        tool(9,"get_properties",args={"object":{"id":2}})])
    assert all(x["ok"] for x in rs),rs
    checkpoints=[e for e in r["events"] if e["op"]=="preview-checkpoint"]
    assert not checkpoints[0]["layoutSourcesCaptured"] and not checkpoints[1]["layoutSourcesCaptured"]
    assert checkpoints[0]["synchronousRenders"]==checkpoints[1]["synchronousRenders"]
    assert checkpoints[0]["imageHash"]==checkpoints[2]["imageHash"] and checkpoints[2]["layoutSourcesCaptured"]
    a=rs[2]["nodes"][0]["layoutSources"];assert a["declared"]["width"]==100 and a["effective"]["width"]==350,a
    assert a["finalSource"]["width"]["stage"]=="widget" and a["finalSource"]["height"]["stage"]=="declared"
    assert a["finalSource"]["width"]["object"]["id"]==3 and a["finalSource"]["width"]["triggerPath"]=="/_alignFlags"
    assert rs[2]["frameSerial"]==rs[3]["frameSerial"] and rs[2]["nodes"]==rs[3]["nodes"]
    assert rs[1]["state"]==rs[4]["state"] and not r["canUndo"]
    assert not rs[5]["positionControl"]["width"]["directEditable"]

    _,rs=run("fresh_edits_and_source_only_verification",[sources(7),edit(10,3,"/_left",40),sources(10,include_layout=False),
        tool(12,"finish_editing",args={}),sources(14)],dirty=True)
    assert rs[2]["nodes"][0]["layoutSources"]["effective"]["width"]==330 and rs[2]["revision"]==rs[1]["revision"]
    assert not rs[2]["evidence"]["geometry"] and rs[3]["error"]["code"]=="verification_required"
    assert rs[4]["nodes"][0]["layout"]["contentSize"]["width"]==330
    _,rs=run("size_control_is_advisory",[edit(7,2,"/_contentSize/width",123),sources(10)],dirty=True)
    assert rs[0]["ok"] and rs[1]["nodes"][0]["layoutSources"]["declared"]["width"]==123 and rs[1]["nodes"][0]["layoutSources"]["effective"]["width"]==350

    data=fixture();data[2]["_active"]=False
    _,rs=run("hidden_config_and_defaults",[sources(7)],data=data)
    assert not rs[0]["nodes"][0]["positionControl"]["width"]["directEditable"]
    assert rs[0]["nodes"][0]["layoutSources"]["available"]
    data=fixture();data[2].pop("_contentSize");data[3]["_enabled"]=False
    _,rs=run("missing_dimensions_use_default",[sources(7)],data=data)
    assert rs[0]["nodes"][0]["layoutSources"]["finalSource"]["height"]["stage"]=="default"

    for mode,expected in ((0,100),(1,80),(2,100)):
        data=fixture();data[3]={"__type__":"cc.Sprite","node":ref(2),"_enabled":True,"_spriteFrame":{"__uuid__":SPRITE},"_sizeMode":mode,"_type":0}
        _,rs=run("sprite_size_"+str(mode),[sources(7)],data=data)
        report=rs[0]["nodes"][0]["layoutSources"]
        assert report["effective"]["width"]==expected and report["finalSource"]["width"]["stage"]==("declared" if mode==0 else "sprite-size"),report
    data=fixture();data[3]={"__type__":"cc.Sprite","node":ref(2),"_enabled":True,"_spriteFrame":{"__uuid__":"missing"},"_sizeMode":1,"_type":0}
    _,rs=run("missing_sprite_is_configured_without_write",[sources(7)],data=data)
    assert not rs[0]["nodes"][0]["positionControl"]["width"]["directEditable"] and rs[0]["nodes"][0]["layoutSources"]["finalSource"]["width"]["stage"]=="declared"

    for mode in (0,1,2,3):
        data=fixture();data[3]=label(2,"A\nA");data[3]["_N$overflow"]=mode
        _,rs=run("label_overflow_"+str(mode),[sources(7)],data=data)
        report=rs[0]["nodes"][0]["layoutSources"]
        assert any(w["stage"]=="text-measure" for w in report["writes"]),report
        assert rs[0]["nodes"][0]["positionControl"]["height"]["directEditable"]==(mode in (1,2))
    data=fixture();data[3]=label(2,"AAAA AAAA AAAA");data[3].update(_isSystemFontUsed=False)
    data[3]["_N$file"]={"__uuid__":FONT};data[3]["_N$overflow"]=3;data[3]["_fontSize"]=16;data[3]["_lineHeight"]=20
    _,rs=run("bmfont_resize_height",[sources(7)],data=data)
    report=rs[0]["nodes"][0]["layoutSources"]
    assert any(w["stage"]=="bmfont-measure" and w["axis"]=="height" for w in report["writes"]) and report["finalSource"]["width"]["stage"]=="declared",report
    data=fixture();data[3]={"__type__":"cc.RichText","node":ref(2),"_enabled":True,"_N$string":"富文本","_N$fontSize":20,"_N$lineHeight":24,"_N$maxWidth":90,"_isSystemFontUsed":True,"_fontFamily":"Arial"}
    _,rs=run("richtext_auto_size",[sources(7)],data=data)
    assert any(w["componentType"]=="cc.RichText" for w in rs[0]["nodes"][0]["layoutSources"]["writes"])

    data=fixture();data[3]={"__type__":"cc.Layout","node":ref(1),"_enabled":True,"_N$layoutType":1,"_resize":2};data[1]["_components"]=[ref(3)];data[2]["_components"]=[]
    _,rs=run("layout_children_and_container",[sources(7),sources(9,node_id=1)],data=data)
    assert rs[0]["nodes"][0]["layoutSources"]["finalSource"]["width"]["stage"]=="layout"
    data[3]["_resize"]=1;data[3]["_N$layoutType"]=0
    _,rs=run("basic_layout_container",[sources(7,node_id=1)],data=data)
    assert rs[0]["nodes"][0]["layoutSources"]["finalSource"]["width"]["stage"]=="layout"

    data=fixture();data[3]={"__type__":"cc.Sprite","node":ref(2),"_enabled":True,"_sizeMode":0,"_type":0,"_spriteFrame":{"__uuid__":SPRITE}}
    data[1]["_components"]=[ref(4)];data.append({"__type__":"cc.ProgressBar","node":ref(1),"_enabled":True,"_N$barSprite":ref(3),"_N$mode":0,"_N$totalLength":200,"_N$progress":0.25,"_N$reverse":False})
    _,rs=run("progress_bar_last_writer",[sources(7)],data=data)
    assert rs[0]["nodes"][0]["layoutSources"]["effective"]["width"]==50 and rs[0]["nodes"][0]["layoutSources"]["finalSource"]["width"]["stage"]=="progress-bar"

    data=fixture();data[1]["_trs"]["array"][7]=1.28;data[1]["_eulerAngles"]["z"]=20;data[1]["_trs"]["array"][5]=0.17364817766693033;data[1]["_trs"]["array"][6]=0.984807753012208
    _,rs=run("ancestor_transform_is_not_local_size_writer",[sources(7)],data=data)
    report=rs[0]["nodes"][0]["layoutSources"]
    assert report["effective"]["width"]!=report["transform"]["worldBounds"]["width"] and report["ancestorTransforms"][0]["scale"]["x"]==1.28

    data=fixture();data[1]["_components"]=[ref(4)];data.append({"__type__":"cc.Animation","node":ref(1),"_enabled":True,"_defaultClip":{"__uuid__":CLIP},"_clips":[{"__uuid__":CLIP}],"playOnLoad":False})
    r,rs=run("animation_explicitly_outside_static_scope",[command(7,"animation.control",dict(clip=CLIP,action="seek",time=0.5)),
        action(10,"preview-checkpoint"),sources(10),action(10,"preview-checkpoint")],data=data)
    assert all(x["ok"] for x in rs),rs
    report=rs[1]["nodes"][0]["layoutSources"]
    assert report["effective"]["width"]==350 and report["previewEffective"]["width"]==500 and rs[1]["nodes"][0]["layout"]["size"]["width"]==500
    assert report["postLayoutInfluences"] and not report["previewMatchesStatic"]
    points=[e for e in r["events"] if e["op"]=="preview-checkpoint"]
    assert points[0]["animationTime"]==points[1]["animationTime"]==0.5 and not points[1]["animationPlaying"]

    _,rs=run("reference_metadata_source",[command(7,"reference.create",dict(parent={"id":1},path=str(texture))),sources(9,node_id=-2)])
    assert rs[1]["nodes"][0]["layoutSources"]["origin"]=="referenceMetadata" and rs[1]["nodes"][0]["layoutSources"]["finalSource"]["width"]["command"]=="reference.update"
    _,rs=run("documents_and_resource_invalidation",[sources(7),action(10,"new-tab",path=str(OTHER)),action(13,"wait-workspace-ready",tab=2),command(15,"workspace.list"),
        sources(17,documentTab=2),sources(19,documentTab=1),action(21,"workspace-load-invalidate"),sources(21,documentTab=1)])
    assert rs[2]["nodes"][0]["layoutSources"]["effective"]["width"]==330 and rs[3]["nodes"][0]["layoutSources"]["effective"]["width"]==350
    assert rs[4]["frameSerial"]>rs[3]["frameSerial"]
    print("All GUI layout source checks passed.")


if __name__=="__main__":main()
