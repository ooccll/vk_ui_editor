"""Spatial queries against real preview geometry, masks and independent pixel oracles."""
import argparse
import copy
import json
import math
import os
from pathlib import Path
import subprocess
from PIL import Image, ImageDraw
from gui_ai_commands import action, command, values
from gui_inspector_edit import node, label, ref

ROOT=Path(__file__).resolve().parents[1]
OUT=ROOT/"tests/out/gui_ai_spatial"
PROJECT=OUT/"project"
PREFABS=PROJECT/"assets/Prefab"
SOURCE=PREFABS/"Spatial.prefab"
OTHER=PREFABS/"Other.prefab"
RING="40000000-0000-4000-8000-000000000001"
SOLID="40000000-0000-4000-8000-000000000002"
CLIP="40000000-0000-4000-8000-000000000003"


def fixture():
    def rect(name,owner,size,pos=(0,0),components=(),children=()):
        n=node(name,parent=owner,components=components,children=children)
        n["_contentSize"].update(width=size[0],height=size[1]);n["_trs"]["array"][:2]=pos
        return n
    def sprite(owner,uuid):
        return {"__type__":"cc.Sprite","node":ref(owner),"_enabled":True,"_spriteFrame":{"__uuid__":uuid},"_type":0,"_sizeMode":0,"_isTrimmedMode":True}
    return [{"__type__":"cc.Prefab","data":ref(1)},rect("Root",None,(400,300),children=(2,3,4,5,6)),
        rect("Ring",1,(80,80),components=(7,)),rect("InHole",1,(20,20),components=(8,)),
        rect("Edge",1,(20,20),(40,0),components=(9,)),rect("Far",1,(20,20),(120,0),components=(10,)),
        rect("Text",1,(60,30),(0,-80),components=(11,)),sprite(2,RING),sprite(3,SOLID),sprite(4,SOLID),sprite(5,SOLID),label(6,"Spatial")]


def spatial(mode="pixels",relations=("intersects",),**extra):
    s={"reference":{"node":{"id":2},"bounds":{"kind":"image","clip":"clipped"}},
       "candidateBounds":{"kind":"image","clip":"clipped"},"mode":mode,"relations":list(relations)}
    s.update(extra)
    return s


def query(frame=7,s=None,**extra):
    p={"select":{"all":[{"field":"componentType","op":"exact","value":"cc.Sprite"}]},"spatial":s or spatial()}
    p.update(extra)
    return command(frame,"node.query",p)


def ids(r):
    assert r["ok"],r
    return [x["id"] for x in r["nodes"]]


def main():
    parser=argparse.ArgumentParser();parser.add_argument("--exe",type=Path,default=ROOT/"gui_imgui/build/vk_ui_editor_debug.exe");args=parser.parse_args()
    PREFABS.mkdir(parents=True,exist_ok=True)
    texture=PROJECT/"assets/Texture";texture.mkdir(parents=True,exist_ok=True)
    for name,size,uuid in (("Ring",80,RING),("Solid",20,SOLID)):
        image=Image.new("RGBA",(size,size),(40,150,240,255))
        if name=="Ring":ImageDraw.Draw(image).rectangle((20,20,59,59),fill=(0,0,0,0))
        path=texture/(name+".png");image.save(path)
        path.with_suffix(".png.meta").write_text(json.dumps({"uuid":name,"importer":"texture","subMetas":{name:{"uuid":uuid,"rawTextureUuid":name,
            "width":size,"height":size,"rawWidth":size,"rawHeight":size,"trimX":0,"trimY":0,"offsetX":0,"offsetY":0}}}),encoding="utf-8")
    anim=PROJECT/"assets/Animation";anim.mkdir(parents=True,exist_ok=True)
    (anim/"Move.anim").write_text(json.dumps({"__type__":"cc.AnimationClip","_name":"Move","_duration":1,"sample":60,"speed":1,"wrapMode":1,
        "curveData":{"paths":{"InHole":{"props":{"position":[{"frame":0,"value":{"x":40,"y":0}},{"frame":1,"value":{"x":40,"y":0}}]}}}},"events":[]}),encoding="utf-8")
    (anim/"Move.anim.meta").write_text(json.dumps({"uuid":CLIP,"importer":"animation-clip"}),encoding="utf-8")
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"]="1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"]=str(OUT/"clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"]=str(OUT/"bridge")

    def run(name,actions,data=None,dirty=False):
        data=fixture() if data is None else data
        SOURCE.write_text(json.dumps(data,ensure_ascii=False),encoding="utf-8");original=SOURCE.read_bytes()
        other=copy.deepcopy(data);other[3]["_trs"]["array"][0]=40;OTHER.write_text(json.dumps(other),encoding="utf-8")
        actions=[action(3,"hover",target="tab:1"),action(4,"ai-test-begin")]+actions
        script=OUT/(name+"_script.json");report=OUT/(name+".json")
        script.write_text(json.dumps(actions,ensure_ascii=False),encoding="utf-8")
        p=subprocess.run([str(args.exe),"--no-state","--no-auto-index","--ui-scale","1","--prefab-root",str(PREFABS),"--open",str(SOURCE),"--inspect-node","1",
            "--shot",str(OUT/(name+".png")),"--shot-frames",str(max(a["frame"] for a in actions)+6),"--edit-script",str(script),"--edit-report",str(report)],
            cwd=ROOT,capture_output=True,timeout=90)
        assert p.returncode==0,(name,p.stdout.decode("utf-8",errors="replace"),p.stderr.decode("utf-8",errors="replace"))
        r=json.loads(report.read_text(encoding="utf-8"));assert not [e for e in r["events"] if e["error"]],(name,r["events"])
        assert SOURCE.read_bytes()==original and r["dirty"]==dirty,name
        print("RUN",name,flush=True);return r,values(r)

    r,rs=run("holes_relations_and_pixel_oracle",[
        action(7,"preview-checkpoint"),query(s=spatial("bbox")),query(),
        query(s=spatial(relations=("inside",))),query(s=spatial(relations=("outside",))),
        query(s=spatial(relations=("contains",),includeReference=True)),
        action(7,"spatial-pixel-oracle",a=2,b=4),action(7,"preview-checkpoint")])
    assert ids(rs[0])==[3,4] and ids(rs[1])==[4] and ids(rs[2])==[] and ids(rs[3])==[3,4,5] and ids(rs[4])==[2]
    oracle=next(e for e in r["events"] if e["op"]=="spatial-pixel-oracle")
    assert rs[1]["nodes"][0]["spatial"]["relations"]["pixels"]==oracle["pixels"]
    assert oracle["pixels"]["intersection"]==200 and oracle["pixels"]["outside"]==200
    points=[e for e in r["events"] if e["op"]=="preview-checkpoint"]
    assert points[0]["imageHash"]==points[1]["imageHash"] and not r["canUndo"]

    near=spatial("bbox",metrics=[{"field":"distance","max":80}],orderBy="distance");near.pop("relations")
    r,rs=run("distance_thresholds_and_paging",[query(s=near,limit=1),query(s=near,limit=1,offset=1),query(s=near,limit=1,offset=2),
        query(s=spatial("bbox",metrics=[{"field":"centerDelta.x","absolute":True,"max":1}])),
        query(s=spatial("bbox",reference={"rect":{"left":0,"top":0,"width":1600,"height":900}},relations=("inside",)))])
    assert [ids(x)[0] for x in rs[:3]]==[3,4,5] and all(x["total"]==3 for x in rs[:3])
    assert rs[0]["nextOffset"]==1 and rs[1]["nextOffset"]==2 and not rs[2]["hasMore"]
    assert ids(rs[3])==[3] and ids(rs[4])==[2,3,4,5]
    assert rs[2]["nodes"][0]["spatial"]["metrics"]["distance"]==70

    r,rs=run("cache_projection_and_budget",[action(7,"preview-checkpoint"),query(s=spatial(maxCandidates=2)),action(7,"preview-checkpoint"),
        query(),action(7,"preview-checkpoint"),query(include=["bounds","layout"],bounds={"kinds":["control"]}),action(7,"preview-checkpoint"),
        command(9,"view.set",{"zoom":1.8,"panX":30,"panY":-20}),query(9),action(11,"workspace-load-invalidate"),query(11)])
    assert rs[0]["error"]["code"]=="candidate_limit_exceeded" and rs[0]["error"]["details"]["candidateCount"]==3
    points=[e for e in r["events"] if e["op"]=="preview-checkpoint"]
    assert points[0]["visualProbeCount"]==points[1]["visualProbeCount"]==0
    assert points[2]["visualProbeCount"]==points[3]["visualProbeCount"] and 0<points[3]["pixelMaskBytes"]<=64*1024*1024
    assert ids(rs[1])==ids(rs[2])==ids(rs[4])==ids(rs[5])==[4]
    assert list(rs[2]["nodes"][0]["bounds"]["kinds"])==["control"]
    assert rs[5]["frameSerial"]>rs[1]["frameSerial"]

    data=fixture();data[10]["_spriteFrame"]["__uuid__"]="missing";data[3]["_active"]=False
    r,rs=run("empty_unknown_and_reference_failure",[query(s=spatial(relations=("outside",))),
        query(s=spatial(reference={"node":{"id":3},"bounds":{"kind":"image","clip":"clipped"}})),
        query(s=spatial(reference={"node":{"id":2,"token":999999}}))],data)
    assert ids(rs[0])==[4] and not rs[0]["complete"]
    summary=rs[0]["spatial"];assert summary["emptyCount"]==1 and summary["unavailableCount"]==1 and summary["unavailableReasons"]=={"missing_resource":1}
    assert summary["unavailableExamples"][0]["object"]["id"]==5
    assert rs[1]["error"]["code"]=="reference_geometry_unavailable" and rs[2]["error"]["code"]=="stale_object"

    move=command(9,"property.apply",{"operations":[{"op":"set_property","object":{"id":3},"path":"/@position/x","value":40}]})
    r,rs=run("fresh_edit_and_receipt",[query(),move,query(9),query(9,root={"id":3})],dirty=True)
    assert ids(rs[0])==[4] and ids(rs[2])==[3,4] and ids(rs[3])==[3]
    assert rs[2]["revision"]>rs[0]["revision"] and rs[2]["frameSerial"]>rs[0]["frameSerial"]

    data=fixture();data[1]["_contentSize"].update(width=140,height=100);data[1]["_components"]=[ref(12)]
    data.append({"__type__":"cc.Mask","node":ref(1),"_enabled":True,"_type":1})
    data[2]["_components"].append(ref(13));data.append({"__type__":"cc.Mask","node":ref(2),"_enabled":True,"_type":0,"_N$inverted":True})
    # First exercise nested transformed ellipse masks without the fully hiding own mask.
    data[13]["_enabled"]=False;data[4]["_eulerAngles"]["z"]=30
    data[4]["_trs"]["array"][5:7]=[math.sin(math.pi/12),math.cos(math.pi/12)];data[4]["_trs"]["array"][7:9]=[1.2,.8]
    r,rs=run("transforms_masks_oracle",[query(),action(7,"spatial-pixel-oracle",a=2,b=4)],data)
    oracle=next(e for e in r["events"] if e["op"]=="spatial-pixel-oracle")
    assert rs[0]["nodes"][0]["spatial"]["relations"]["pixels"]==oracle["pixels"]

    text=spatial(reference={"node":{"id":1}},candidateBounds={"kind":"textInk","clip":"clipped"},relations=("inside",))
    r,rs=run("text_and_visual_union",[query(s=text,select={"all":[{"field":"componentType","op":"exact","value":"cc.Label"}]}),
        query(s=spatial(candidateBounds={"kind":"visual","clip":"clipped"}))])
    assert ids(rs[0])==[6] and ids(rs[1])==[4]

    data=fixture();data[2]["_components"].append(ref(12));text=label(2,"H");text["_N$overflow"]=1;data.append(text)
    imageOnly=spatial(reference={"node":{"id":3},"bounds":{"kind":"image","clip":"clipped"}})
    visual=copy.deepcopy(imageOnly);visual["candidateBounds"]["kind"]="visual"
    select={"all":[{"field":"id","op":"exact","value":2}]}
    r,rs=run("union_of_image_and_text_pixels",[query(s=imageOnly,select=select),query(s=visual,select=select),
        action(7,"spatial-pixel-oracle",a=3,b=2,bKind="visual")],data)
    assert ids(rs[0])==[] and ids(rs[1])==[2]
    oracle=next(e for e in r["events"] if e["op"]=="spatial-pixel-oracle")
    assert rs[1]["nodes"][0]["spatial"]["relations"]["pixels"]==oracle["pixels"]

    data=fixture();data[1]["_components"]=[ref(12)];data.append({"__type__":"cc.Animation","node":ref(1),"_enabled":True,"_clips":[{"__uuid__":CLIP}],"_defaultClip":{"__uuid__":CLIP},"playOnLoad":False})
    r,rs=run("animation_state",[query(),command(9,"animation.control",{"clip":CLIP,"action":"seek","time":.5}),
        action(10,"preview-checkpoint"),query(10),action(10,"preview-checkpoint")],data)
    assert ids(rs[0])==[4] and ids(rs[2])==[3,4]
    points=[e for e in r["events"] if e["op"]=="preview-checkpoint"];assert points[0]["animationTime"]==points[1]["animationTime"]==.5 and not points[1]["animationPlaying"]

    r,rs=run("documents_and_reference_views",[command(7,"reference.create",{"parent":{"id":1},"path":str(texture/"Ring.png")}),
        query(9,s=spatial(reference={"node":{"id":-2},"bounds":{"kind":"image"}})),action(11,"new-tab",path=str(OTHER)),action(14,"wait-workspace-ready",tab=2),command(15,"workspace.list"),
        command(16,"node.query",query()["args"]["parameters"],documentTab=2),
        command(18,"node.query",query(s=spatial(reference={"node":{"id":-2},"bounds":{"kind":"image"}}))["args"]["parameters"],documentTab=2),
        command(20,"node.query",query()["args"]["parameters"],documentTab=1)])
    assert ids(rs[1])==[2,4] and ids(rs[3])==[3,4] and rs[4]["error"]["code"]=="invalid_reference" and ids(rs[5])==[4]
    r,rs=run("same_document_reference_isolation",[command(7,"reference.create",{"parent":{"id":1},"path":str(texture/"Ring.png")}),
        query(9,s=spatial(reference={"node":{"id":-2},"bounds":{"kind":"image"}})),action(11,"new-tab",path=str(SOURCE)),action(14,"wait-workspace-ready",tab=2),command(15,"workspace.list"),
        command(17,"node.query",query(s=spatial(reference={"node":{"id":-2},"bounds":{"kind":"image"}}))["args"]["parameters"],documentTab=2,envelope={"workspaceId":2}),
        command(19,"node.query",query(s=spatial(reference={"node":{"id":-2},"bounds":{"kind":"image"}}))["args"]["parameters"],documentTab=1,envelope={"workspaceId":1})])
    assert rs[3]["error"]["code"]=="invalid_reference" and ids(rs[4])==ids(rs[1])==[2,4]
    print("All GUI spatial checks passed.",flush=True)


if __name__=="__main__":main()
