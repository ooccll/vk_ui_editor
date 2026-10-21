"""GPU rendering checks against analytical pixels and the retained CPU backend.

The synthetic scene exercises alpha/additive blending, rotated/trimmed atlas
frames, nine-slice, tiles, all fill modes, nested/inverted masks and text.
Optional --achievement runs real-time Present(1) benchmarks on the reported asset.
"""
import argparse
import hashlib
import json
import statistics
import subprocess
import uuid
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_gpu_preview"
EXE = ROOT / "gui_imgui/build/vk_ui_editor_debug.exe"


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False), encoding="utf-8")


def fixture():
    project = OUT / "project/assets"
    data = [{"__type__": "cc.Prefab", "data": {"__id__": 1}}]

    def node(name, x=0, y=0, w=100, h=100, parent=1, **extra):
        idx = len(data)
        value = {"__type__": "cc.Node", "_name": name, "_active": True,
                 "_parent": {"__id__": parent}, "_children": [], "_components": [],
                 "_contentSize": {"width": w, "height": h},
                 "_anchorPoint": {"x": .5, "y": .5},
                 "_trs": {"array": [x, y, 0, 0, 0, 0, 1, 1, 1, 1]}, **extra}
        data.append(value)
        if idx != 1:
            data[parent]["_children"].append({"__id__": idx})
        return idx

    def comp(n, kind, **extra):
        idx = len(data)
        data.append({"__type__": kind, "node": {"__id__": n}, "_enabled": True, **extra})
        data[n]["_components"].append({"__id__": idx})
        return idx

    def texture(name, pixels, **meta):
        path = project / "Textures" / (name + ".png")
        path.parent.mkdir(parents=True, exist_ok=True)
        Image.fromarray(pixels.astype(np.uint8)).save(path)
        tex, frame = str(uuid.uuid5(uuid.NAMESPACE_URL, name)), str(uuid.uuid5(uuid.NAMESPACE_DNS, name))
        h, w, _ = pixels.shape
        write(path.with_suffix(".png.meta"), {"uuid": tex, "importer": "texture", "type": "sprite",
              "subMetas": {name: {"uuid": frame, "importer": "sprite-frame", "rawTextureUuid": tex,
                                   "width": w, "height": h, "rawWidth": w, "rawHeight": h,
                                   "trimX": 0, "trimY": 0, "rotated": False, **meta}}})
        return frame

    def sprite(n, frame, **extra):
        return comp(n, "cc.Sprite", _spriteFrame={"__uuid__": frame}, _sizeMode=0,
                    _srcBlendFactor=770, _dstBlendFactor=extra.pop("_dstBlendFactor", 771), **extra)

    node("Root", w=1600, h=900)
    white = texture("white", np.full((8, 8, 4), 255))
    rgba = np.full((16, 16, 4), 255)
    rgba[:8, :8, :3] = [255, 0, 0]
    rgba[:8, 8:, :3] = [0, 255, 0]
    rgba[8:, :8, :3] = [0, 0, 255]
    rgba[8:, 8:, :3] = [255, 255, 0]
    pattern = texture("pattern", rgba)
    border = np.full((16, 16, 4), 255)
    border[2:-2, 2:-2, :3] = [0, 0, 255]
    sliced = texture("sliced", border, borderLeft=2, borderRight=2, borderTop=2, borderBottom=2)
    maskpixels = np.full((16, 16, 4), 255)
    maskpixels[:, 8:, 3] = 0
    maskframe = texture("mask", maskpixels)
    trimmed = texture("trimmed", rgba, rawWidth=32, rawHeight=32, offsetX=4, offsetY=2)
    # Rotation metadata is applied by AtlasCache; sample parity verifies UV handling.
    rotated = texture("rotated", rgba, rotated=True)
    cells = {}

    def cell(name, column, row, frame=pattern, **extra):
        x, y = 130 + column * 190, 130 + row * 200
        n = node(name, x-800, 450-y, **extra)
        cells[name] = (x, y, n)
        if frame:
            sprite(n, frame)
        return n

    cell("simple", 0, 0)
    n = cell("alpha", 1, 0, white, _opacity=128, _color={"r":255,"g":0,"b":0,"a":255})
    n = cell("add", 2, 0, white, _opacity=128, _color={"r":255,"g":0,"b":0,"a":255})
    second = node("addGreen", 130+2*190-800, 450-130, _opacity=128, _color={"r":0,"g":255,"b":0,"a":255})
    sprite(second, white, _dstBlendFactor=1)
    n = cell("nine", 3, 0, None); sprite(n, sliced, _type=1)
    n = cell("tiled", 4, 0, None); sprite(n, pattern, _type=2)
    n = cell("trim", 5, 0, None); sprite(n, trimmed, _isTrimmedMode=False)
    cell("atlasRotation", 6, 0, rotated)
    for column, kind in enumerate((0, 1, 2)):
        n = cell("fill"+str(kind), column, 1, None)
        sprite(n, white, _type=3, _fillType=kind, _fillStart=0, _fillRange=.25,
               _fillCenter={"x":.5,"y":.5})
    for column, kind in enumerate((0, 1, 2), 3):
        n = cell("mask"+str(kind), column, 1, white)
        comp(n, "cc.Mask", _type=kind, _spriteFrame={"__uuid__":maskframe}, **{"_N$alphaThreshold":.5})
    n = cell("inverted", 6, 1, None, w=50, h=50)
    comp(n, "cc.Mask", _type=1, **{"_N$inverted":True})
    child = node("maskedChild", parent=n)
    sprite(child, white)
    n = cell("nested", 0, 2, None)
    comp(n, "cc.Mask", _type=1)
    child=node("rectMask", x=25, parent=n)
    comp(child, "cc.Mask", _type=0)
    sprite(child, white)
    n=cell("rotation", 1, 2, white)
    data[n]["_eulerAngles"]={"z":45}
    n=cell("reflection", 2, 2)
    data[n]["_trs"]["array"][7]=-1
    n=cell("text", 3, 2, None, w=160, h=80)
    comp(n,"cc.Label", **{"_N$string":"GPU 文字", "_fontSize":24,"_N$fontFamily":"Arial", "_N$overflow":1})
    comp(n,"cc.LabelShadow",_offset={"x":3,"y":-3},_blur=2,_color={"r":0,"g":0,"b":0,"a":255})
    n=cell("rich", 4, 2, None, w=160, h=80)
    comp(n,"cc.RichText", **{"_N$string":"<color=#ff0000>Rich</color> Text", "_N$fontSize":24,"_N$maxWidth":160})
    n=cell("flip",5,2)
    comp(n,"cc.SpriteExt",flippedX=True,flippedY=True)
    n=cell("smallNine",6,2,None,w=3,h=3);sprite(n,sliced,_type=1)
    # Engine-specific features: the CPU ellipse/tile implementation is not an
    # oracle for these. Check independently known interior pixels instead.
    for column, segments in enumerate((4,6,10)):
        n=cell("polygon"+str(segments),column,3,None)
        comp(n,"cc.Mask",_type=1,_segments=segments)
        if segments==4:
            # All forty ancestor masks must stay on the GPU, including the
            # recorded/background path tested by gpu_prepared_test.cpp.
            for depth in range(40):
                n=node("deepMask"+str(depth),parent=n)
                comp(n,"cc.Mask",_type=0)
        sprite(n,white)
    n=cell("borderedTile",3,3,None);sprite(n,sliced,_type=2)
    n=cell("flippedTile",4,3,None);sprite(n,pattern,_type=2)
    comp(n,"cc.SpriteExt",flippedX=True,flippedY=True)
    tiny=texture("tiny",np.full((1,1,4),[60,120,180,255]))
    n=cell("denseTile",5,3,None,w=180,h=180);sprite(n,tiny,_type=2)
    n=cell("invertedPolygon",6,3,None,w=100,h=100)
    comp(n,"cc.Mask",_type=1,_segments=4,**{"_N$inverted":True})
    child=node("polygonChild",parent=n);sprite(child,white)
    widepixels=np.zeros((8,20000,4),dtype=np.uint8)
    widepixels[:,:,0]=(np.arange(20000)//2048*20)[None,:]
    widepixels[:,:,1]=(np.arange(8)*20)[:,None]
    widepixels[:,:,2]=((np.arange(20000)&1)*255)[None,:];widepixels[:,:,3]=255
    wide=texture("wide",widepixels)
    n=node("wideSpriteSource",_active=False,w=20000,h=8);sprite(n,wide)
    widepixels[:,:,:3]=255;widepixels[:,10000:,3]=0
    wide_mask=texture("wide_mask",widepixels)
    n=node("wideMaskSource",_active=False,w=20000,h=8);sprite(n,wide_mask)
    periodic=texture("periodic",np.array([[[255,0,0,255],[0,255,0,255],[0,0,255,255]]],dtype=np.uint8))
    n=node("periodicSpriteSource",_active=False,w=20000,h=8);sprite(n,periodic,_type=2)
    rectangular=np.zeros((6,10,4),dtype=np.uint8)
    rectangular[:,:,0]=(np.arange(10)*20)[None,:]
    rectangular[:,:,1]=(np.arange(6)*30)[:,None];rectangular[:,:,2:]=255
    rectangular_frame=texture("rectangular_rotated",rectangular,rotated=True,width=6,height=10,
        rawWidth=10,rawHeight=14,offsetX=1,offsetY=-1,borderLeft=1,borderRight=2,borderTop=2,borderBottom=3)
    n=node("rectangularRotatedSource",_active=False,w=6,h=10);sprite(n,rectangular_frame)
    prefab=project/"Prefab"/"Gpu.prefab"
    write(prefab,data)
    return prefab,cells


def render(prefab, name, backend, actions=None, frames=6, extra=()):
    png=OUT/(name+".png"); report=OUT/(name+".json"); script=OUT/(name+"_script.json")
    write(script, actions if actions is not None else [
        {"frame":2,"op":"preview-save","path":str(png)},
        {"frame":3,"op":"preview-checkpoint"}])
    result=subprocess.run([str(EXE),"--open",str(prefab),"--prefab-root",str(prefab.parent),
        "--no-state","--no-auto-index","--preview-state",'{"show_background":false}',"--preview-renderer",backend,
        "--shot",str(OUT/(name+"_ui.png")),"--shot-frames",str(frames),
        "--edit-script",str(script),"--edit-report",str(report),*extra],capture_output=True,timeout=150)
    assert result.returncode==0,result.stderr.decode("utf-8",errors="replace")
    payload=json.loads(report.read_text("utf-8"))
    assert not [e for e in payload["events"] if e.get("error")],payload["events"]
    return payload


def main():
    parser=argparse.ArgumentParser();parser.add_argument("--achievement",action="store_true")
    args=parser.parse_args();OUT.mkdir(parents=True,exist_ok=True)
    prefab,cells=fixture();before=prefab.read_bytes()
    gpu=render(prefab,"gpu","gpu");render(prefab,"cpu","cpu")
    checkpoint=next(e for e in gpu["events"] if e["op"]=="preview-checkpoint")
    assert checkpoint["renderer"]=="gpu",checkpoint
    a=np.array(Image.open(OUT/"gpu.png"));b=np.array(Image.open(OUT/"cpu.png"))
    def pixel(name,dx=0,dy=0):
        x,y,_=cells[name];return a[y+dy,x+dx]
    def equal(actual,expected,tolerance=2):
        assert np.max(np.abs(actual.astype(int)-expected))<=tolerance,(actual,expected)
    equal(pixel("alpha"),[128,0,0,128]);equal(pixel("add"),[128,128,0,192])
    # Verify the actual ImGui presentation does not multiply alpha a second time.
    ui_image=np.array(Image.open(OUT/"gpu_ui.png"))
    view=gpu["controls"]["preview-view"];zoom=gpu["zoom"]
    origin=((view[0]+view[2])/2-800*zoom+gpu["pan"][0],
            (view[1]+view[3])/2-450*zoom+gpu["pan"][1])
    px,py,_=cells["alpha"]
    displayed=ui_image[round(origin[1]+py*zoom),round(origin[0]+px*zoom),:3]
    equal(displayed,[138,10,12])
    equal(pixel("simple",-25,-25),[255,0,0,255]);equal(pixel("reflection",-25,-25),[0,255,0,255])
    equal(pixel("flip",-25,-25),[255,255,0,255])
    equal(pixel("nine",-49,0),[255,255,255,255]);equal(pixel("nine"),[0,0,255,255])
    assert pixel("mask1",-45,-45)[3]==0 and pixel("mask1")[3]==255
    assert pixel("mask2",-25,0)[3]==255 and pixel("mask2",25,0)[3]==0
    assert pixel("inverted")[3]==0 and pixel("inverted",40,0)[3]==255
    assert pixel("nested",-40,0)[3]==0 and pixel("nested",20,0)[3]==255
    assert pixel("trim",-45,0)[3]==0
    assert pixel("fill0",-40,0)[3]==255 and pixel("fill0",0,0)[3]==0
    assert pixel("fill1",0,40)[3]==255 and pixel("fill1",0,-40)[3]==0
    assert pixel("fill2",20,-20)[3]==255 and pixel("fill2",-20,20)[3]==0
    assert pixel("rotation",60,0)[3]==255 and pixel("rotation",45,45)[3]==0
    assert pixel("polygon4",30,30)[3]==0 and pixel("polygon4",20,20)[3]==255
    assert pixel("polygon6",0,45)[3]==0 and pixel("polygon6",0,40)[3]==255
    assert pixel("polygon10")[3]==255 and pixel("polygon10",45,45)[3]==0
    assert pixel("invertedPolygon",30,30)[3]==255 and pixel("invertedPolygon",20,20)[3]==0
    equal(pixel("borderedTile",-49,0),[255,255,255,255])
    equal(pixel("borderedTile",-34,0),[0,0,255,255])
    equal(pixel("borderedTile",0,-49),[255,255,255,255])
    equal(pixel("denseTile",-80,-80),[60,120,180,255])
    equal(pixel("denseTile",80,80),[60,120,180,255])
    # The preview deliberately retains game-side SpriteExt reflection.
    for dx,dy in ((-40,-40),(40,-40),(-40,40),(40,40)):
        equal(pixel("flip",dx,dy),pixel("simple",-dx-1,-dy-1))
        equal(pixel("flippedTile",dx,dy),pixel("tiled",-dx-1,-dy-1))
    # Opaque and mask interiors match CPU; boundary resampling can differ.
    metrics={}
    for name in ("simple","alpha","add","nine","tiled","trim","atlasRotation","fill0","fill1","fill2","mask0","mask1","mask2","inverted","nested","rotation","reflection","text","rich"):
        x,y,_=cells[name];region=(slice(y-60,y+60),slice(x-85,x+85))
        diff=np.abs(a[region].astype(float)-b[region].astype(float))
        metrics[name]={"mae":float(diff.mean()),"large_difference_fraction":float((diff.max(axis=2)>32).mean())}
        assert metrics[name]["large_difference_fraction"]<.055,(name,metrics[name])
    write(OUT/"comparison.json",metrics)
    assert prefab.read_bytes()==before
    # Text/texture cache invalidates with edits and restores on undo.
    n=cells["simple"][2]
    changed=render(prefab,"edit_undo","gpu",[
        {"frame":2,"op":"preview-checkpoint"},
        {"frame":3,"op":"set","id":n,"path":"/_opacity","value":70},
        {"frame":5,"op":"preview-checkpoint"},
        {"frame":6,"op":"undo"},
        {"frame":8,"op":"preview-checkpoint"}],frames=10)
    points=[e for e in changed["events"] if e["op"]=="preview-checkpoint"]
    assert points[0]["imageHash"]!=points[1]["imageHash"] and points[0]["imageHash"]==points[2]["imageHash"]
    # Unsupported input falls back, then returns to GPU after a supported edit.
    sprite_id=json.loads(prefab.read_text("utf-8"))[n]["_components"][0]["__id__"]
    fallback_prefab=prefab.with_name("Unsupported.prefab")
    unsupported=json.loads(prefab.read_text("utf-8"));unsupported[sprite_id]["_type"]=9
    write(fallback_prefab,unsupported)
    fallback=render(fallback_prefab,"fallback_recovery","gpu",[
        {"frame":2,"op":"preview-checkpoint"},
        {"frame":3,"op":"set","id":sprite_id,"path":"/_type","value":0},
        {"frame":5,"op":"preview-checkpoint"}],frames=7)
    points=[e for e in fallback["events"] if e["op"]=="preview-checkpoint"]
    assert points[0]["renderer"]=="cpu" and points[0]["gpuFallback"]
    assert points[1]["renderer"]=="gpu" and not points[1]["gpuFallback"]
    export_path=EXE.parent/"out"/"Gpu.png"
    render(prefab,"png_export","gpu",[
        {"frame":2,"op":"click","target":"menu-export"},
        {"frame":3,"op":"release","target":"menu-export"},
        {"frame":5,"op":"click","target":"menu-export-png"},
        {"frame":6,"op":"release","target":"menu-export-png"}],frames=9)
    exported=np.array(Image.open(export_path))
    equal(exported[py,px],[255,0,0,128])
    print("PASS GPU blending, atlas, slicing, fill, masks, text, edits and undo")
    if args.achievement:
        achievement=Path(r"G:\HD\sword3-products\tools\CocosCreator\project\assets\Prefab\Achievement\PanelAchievementMian.prefab")
        clip=achievement.parents[2]/"Animation/Achievement/AchievementMian/AniAchievementMianShow.anim"
        hashes=[hashlib.sha256(p.read_bytes()).hexdigest() for p in (achievement,clip)]
        benchmark=OUT/"achievement_benchmark.json"
        render(achievement,"achievement_realtime","gpu",[],frames=780,
               extra=["--inspect-node","2","--animation-benchmark",str(benchmark)])
        report=json.loads(benchmark.read_text("utf-8"));samples=report["samples"]
        warm=[s for s in samples if s["pass"]>=1]
        assert len(warm)>200 and all(s["renderer"]=="gpu" and not s["fallback"] for s in samples)
        assert len({s["cacheBytes"] for s in warm})==1,"Repeated playback grew the texture cache"
        dt=[s["intervalMs"] for s in warm]
        summary={"warm_frames":len(warm),"fps":1000/statistics.mean(dt),"p95_ms":float(np.percentile(dt,95)),
                 "cpu_p95_ms":float(np.percentile([s["cpuMs"] for s in warm],95)),
                 "gpu_p95_ms":float(np.percentile([s["gpuMs"] for s in warm],95)),
                 "first_preview_cpu_ms":report["firstPreviewCpuMs"],"cache_bytes":max(s["cacheBytes"] for s in warm)}
        write(OUT/"achievement_summary.json",summary);print(json.dumps(summary,indent=2))
        assert summary["p95_ms"]<=20,summary
        assert hashes==[hashlib.sha256(p.read_bytes()).hexdigest() for p in (achievement,clip)]
        # Same fixed-step timeline in both backends; warm-up benchmarks above use
        # real elapsed time and visible windows, never this deterministic mode.
        for backend in ("gpu","cpu"):
            actions=[{"frame":frame,"op":"preview-save","path":str(OUT/f"achievement_{backend}_{frame}.png")}
                     for frame in (2,45,78,127,150)]
            render(achievement,"achievement_frames_"+backend,backend,actions,frames=152,
                   extra=["--inspect-node","2","--animation-play"])
        comparisons={}
        for frame in (2,45,78,127,150):
            a=np.array(Image.open(OUT/f"achievement_gpu_{frame}.png")).astype(float)
            b=np.array(Image.open(OUT/f"achievement_cpu_{frame}.png")).astype(float)
            diff=np.abs(a-b)
            comparisons[frame]={"mae":float(diff.mean()),"large_difference_fraction":float((diff.max(axis=2)>32).mean())}
            assert comparisons[frame]["large_difference_fraction"]<.04,(frame,comparisons[frame])
        write(OUT/"achievement_comparison.json",comparisons)
        assert hashes==[hashlib.sha256(p.read_bytes()).hexdigest() for p in (achievement,clip)]


if __name__=="__main__":main()
