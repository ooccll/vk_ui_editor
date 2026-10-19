"""Decode JPGs and send actual WM_DROPFILES messages to the native window."""
import argparse
import json
from pathlib import Path
from PIL import Image
import gui_inspector_edit as ui
from gui_list_view import hover_click
from gui_move_gizmo import skeleton_node


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe",type=Path,default=ui.ROOT/"gui_imgui/build/vk_ui_editor_debug.exe")
    args=ap.parse_args()
    ui.OUT=ui.ROOT/"tests/out/gui_reference_drop"
    ui.PROJECT=ui.OUT/"project";ui.PREFABS=ui.PROJECT/"assets/Prefab"
    ui.PREFABS.mkdir(parents=True,exist_ok=True)
    files=[]
    for name, fmt, options in (("普通.JPG","JPEG",{}),("渐进 图片.jpeg","JPEG",{"progressive":True}),
                               ("透明.png","PNG",{}),("纹理.tga","TGA",{})):
        path=ui.OUT/name
        Image.new("RGB",(96,64),(210,90,30)).save(path,format=fmt,**options)
        files.append(path)
    broken=ui.OUT/"损坏.jpg";broken.write_bytes(b"not an image")
    missing=ui.OUT/"missing.jpg"

    def drop(paths,frame=10,target="preview-view",**extra):
        return {"frame":frame,"op":"drop-files","paths":[str(p) for p in paths],"target":target,**extra}
    def run(name,actions,open=True,dirty=False,**kwargs):
        r,before,after=ui.run(args.exe,name,actions,inspect=8 if open else None,open_prefab=open,
            frames=kwargs.pop("frames",40),**kwargs)
        assert before==after and r["dirty"]==dirty and not r["canUndo"] and not r["canRedo"]
        if open: assert r["document"]==ui.fixture()
        return r
    def refs(r): return sorted(r["temporaryReferences"],key=lambda n:-n["id"])
    def check(r,count):
        nodes=refs(r);assert len(nodes)==count
        for n in nodes:
            assert n["parent"]==1 and n["width"]==96 and n["height"]==64 and n["opacity"]==.5
            bounds=skeleton_node(r,n["id"])["bounds"]
            assert abs(bounds["left"]+bounds["width"]/2-800)<.01
            assert abs(bounds["top"]+bounds["height"]/2-450)<.01
        if nodes: assert r["selected"]==nodes[-1]["id"]
    for path in files:
        r=run("drop_"+path.suffix.lstrip("."),[drop([path],x=.1,y=.8)])
        check(r,1)
        assert next(e for e in r["events"] if e["op"]=="drop-files")["queued"]==1
        selected=run("picker_"+path.suffix.lstrip("."),hover_click(3,"back")+[
            {"frame":6,"op":"reference-file-choice","path":str(path)}]+
            hover_click(8,"node:8",button=1)+hover_click(13,"node-create-reference"))
        assert len(refs(selected))==1 and refs(selected)[0]["parent"]==8
    repeated=run("repeat_drop",[drop([files[0]],frame=2),drop([files[1]],frame=3)])
    check(repeated,2)
    early=run("first_frame_drop",[drop([files[0]],frame=1)])
    check(early,1)
    # 靠画布右下边缘的落点也必须命中：真机上偶发「拖进去没反应」，原因就是落点被多加了一个
    # 客户区原点偏移，画布右侧/底部一条带里的落点会被判成画布外。
    edge=run("edge_drop",[drop([files[0]],x=.99,y=.99)])
    check(edge,1)
    batch=run("batch",[drop(files)])
    check(batch,4);assert [n["path"] for n in refs(batch)]==[str(p) for p in files]
    mixed=run("mixed",[drop([broken,files[0],missing,files[1]])])
    check(mixed,2);assert any("失败 2" in text for text in mixed["log"])
    bad=run("broken",[drop([broken])]);check(bad,0)
    assert any("解码失败" in text for text in bad["log"])
    empty=run("no_document",[drop([files[0]])],open=False)
    check(empty,0);assert any("请先打开或新建" in text for text in empty["log"])
    for target in ("inspector-content","guide-top-ruler","guide-left-ruler"):
        outside=run("outside_"+target,[drop([files[0]],target=target)])
        check(outside,0)
    popup=run("popup",hover_click(8,"menu-file")+[drop([files[0]],frame=12)])
    check(popup,0)
    other=ui.PREFABS/"Other.prefab";other.write_text(json.dumps(ui.fixture()),encoding="utf-8")
    switched=run("document_changed",[drop([files[0]]),{"frame":10,"op":"open","path":str(other)}])
    check(switched,0)
    tab=run("workspace_changed",[drop([files[0]]),{"frame":10,"op":"new-tab","path":str(other)}])
    check(tab,0)
    closed=run("workspace_closed",[{"frame":5,"op":"new-tab","path":str(other)},
        drop([files[0]],frame=12),{"frame":12,"op":"close-tab","tab":2}])
    check(closed,0)
    for scale in (1.5,2):
        result=run("dpi_"+str(scale),[drop([files[1]])],scale=scale);check(result,1)
    # Using the empty document canvas should create only after a prefab exists.
    fresh=run("new_prefab",[{"frame":5,"op":"new-prefab"},{"frame":12,"op":"tree-checkpoint"},
        drop([files[0]],frame=16)],open=False,dirty=True)
    initial=next(e for e in fresh["events"] if e["op"]=="tree-checkpoint")
    assert fresh["document"]==initial["document"] and fresh["dirty"]==initial["dirty"]
    check(fresh,1)
    print("All JPEG and native file drop checks passed.",flush=True)


if __name__=="__main__":
    main()
