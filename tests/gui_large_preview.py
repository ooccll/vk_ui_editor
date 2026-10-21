"""Large logical canvas, viewport panning and full-resolution streaming export."""
import argparse
import json
import os
import subprocess
from pathlib import Path

import numpy as np
from PIL import Image
from gui_ai_commands import action, command, values
from gui_inspector_edit import node, ref

ROOT=Path(__file__).resolve().parents[1]
OUT=ROOT/"tests/out/gui_large_preview"
PROJECT=OUT/"project"
PREFABS=PROJECT/"assets/Prefab"


def main():
    parser=argparse.ArgumentParser();parser.add_argument("--exe",type=Path,default=ROOT/"gui_imgui/build/vk_ui_editor_debug.exe")
    args=parser.parse_args();PREFABS.mkdir(parents=True,exist_ok=True)
    texture=PROJECT/"assets/Texture/white.png";texture.parent.mkdir(parents=True,exist_ok=True)
    Image.new("RGBA",(20000,8),(255,255,255,255)).save(texture)
    texture.with_suffix(".png.meta").write_text(json.dumps({"uuid":"large-white-texture","importer":"texture","subMetas":{
        "white":{"uuid":"large-white-frame","rawTextureUuid":"large-white-texture","width":20000,"height":8,
                 "rawWidth":20000,"rawHeight":8,"trimX":0,"trimY":0}}}),encoding="utf-8")
    root=node("Root",children=(2,4));root["_contentSize"].update(width=20000,height=128)
    background=node("Background",parent=1,components=(3,));background["_contentSize"].update(width=20000,height=128)
    background["_color"].update(r=40,g=80,b=120)
    foreground=node("FarRight",parent=1,components=(5,));foreground["_contentSize"].update(width=100,height=64)
    foreground["_trs"]["array"][0]=9900;foreground["_color"].update(r=200,g=30,b=20);foreground["_opacity"]=128
    def sprite(owner):return {"__type__":"cc.Sprite","node":ref(owner),"_enabled":True,"_type":0,"_sizeMode":0,
                              "_isTrimmedMode":True,"_spriteFrame":{"__uuid__":"large-white-frame"}}
    source=PREFABS/"Large.prefab"
    source.write_text(json.dumps([{"__type__":"cc.Prefab","data":ref(1)},root,background,sprite(2),foreground,sprite(4)]),encoding="utf-8")
    before=source.read_bytes();first=PROJECT/"large.png";second=PROJECT/"panned.png"
    actions=[action(3,"ai-prompt",text="调整大画布并导出完整预览图片"),action(4,"ai-test-begin"),
        command(6,"view.set",{"canvasWidth":20000,"canvasHeight":128,"background":False,"cocosCanvas":True,"centerContent":False,"fit":True}),
        action(10,"preview-checkpoint"),command(12,"export.screenshot",{"path":str(first)}),
        command(15,"view.set",{"zoom":1,"panX":-9900,"panY":0}),action(19,"preview-checkpoint"),
        command(21,"export.screenshot",{"path":str(second)}),
        command(24,"view.set",{"canvasWidth":100000,"canvasHeight":100000,"fit":True}),action(29,"preview-checkpoint")]
    script=OUT/"script.json";report=OUT/"report.json";script.write_text(json.dumps(actions,ensure_ascii=False),encoding="utf-8")
    environment={**os.environ,"PREFAB_AI_DISABLE_DISCOVERY":"1","PREFAB_PREVIEW_NODE_CLIPBOARD_FILE":str(OUT/"clipboard.json"),
                 "PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR":str(OUT/"bridge")}
    process=subprocess.run([str(args.exe),"--no-state","--no-auto-index","--ui-scale","1","--open",str(source),
        "--prefab-root",str(PREFABS),"--shot",str(OUT/"ui.png"),"--shot-frames","34",
        "--edit-script",str(script),"--edit-report",str(report)],env=environment,capture_output=True,timeout=150)
    assert process.returncode==0,process.stderr.decode("utf-8",errors="replace")
    data=json.loads(report.read_text("utf-8"))
    assert not [e for e in data["events"] if e.get("error")],data["events"]
    assert all(value["ok"] for value in values(data)),values(data)
    checkpoints=[event for event in data["events"] if event["op"]=="preview-checkpoint"]
    assert len(checkpoints)==3 and all(c["renderer"]=="gpu" and not c["gpuFallback"] for c in checkpoints),checkpoints
    assert checkpoints[0]["imageHash"]==checkpoints[1]["imageHash"]
    assert checkpoints[1]["gpuView"]["rectangle"][0]>19000,checkpoints[1]["gpuView"]
    assert checkpoints[1]["gpuView"]["textureSize"][0]<2000
    assert data["imageSize"]==[100000,100000] and data["imageHashLimited"]
    assert 0<data["zoom"]<.01,data["zoom"]
    assert max(data["gpuView"]["textureSize"])<=2048,data["gpuView"]
    a=np.array(Image.open(first).convert("RGBA"));b=np.array(Image.open(second).convert("RGBA"))
    assert a.shape==(128,20000,4) and np.array_equal(a,b)
    assert a[64,100].tolist()==[40,80,120,255],a[64,100]
    assert np.max(np.abs(a[64,19900].astype(int)-[120,55,70,255]))<=1,a[64,19900]
    assert source.read_bytes()==before
    print("PASS 20000px canvas, viewport panning, full PNG export and 100000px canvas overview")


if __name__=="__main__":main()
