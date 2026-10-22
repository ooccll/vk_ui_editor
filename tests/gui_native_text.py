"""Verify a copied EXE renders system/asset fonts without any Skia runtime."""
import argparse
import json
import os
import shutil
import tempfile
from pathlib import Path
from PIL import Image

import gui_gpu_preview as preview


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe",type=Path,default=preview.EXE)
    args=parser.parse_args()
    directory=preview.ROOT/"tests/out/gui_native_text";directory.mkdir(parents=True,exist_ok=True)
    root=Path(tempfile.mkdtemp(prefix="run-",dir=directory))
    binary=root/"application/vk_ui_editor_debug.exe";binary.parent.mkdir()
    shutil.copyfile(args.exe,binary)
    assert not list(binary.parent.glob("*.dll"))
    os.environ["PREFAB_PREVIEW_SKIA_DLL"]=str(root/"does-not-exist.dll")
    os.environ["LOCALAPPDATA"]=str(root/"localappdata")
    preview.EXE=binary;preview.OUT=root/"results"
    prefab,cells=preview.fixture()
    data=json.loads(prefab.read_text("utf-8"))
    fonts=prefab.parent.parent/"Fonts";fonts.mkdir()
    font=fonts/"Explicit.ttf";shutil.copyfile("C:/Windows/Fonts/consola.ttf",font)
    font.with_suffix(".ttf.meta").write_text(json.dumps({"uuid":"native-explicit-font","importer":"ttf-font"}),encoding="utf-8")
    for attempt in ("system","ttf","system_again"):
        for component in data:
            if component.get("__type__")=="cc.Label":
                component["_isSystemFontUsed"]=attempt!="ttf"
                component["_N$file"]={"__uuid__":"native-explicit-font"} if attempt=="ttf" else None
            if component.get("__type__")=="cc.RichText":
                component["_N$font"]={"__uuid__":"native-explicit-font"} if attempt=="ttf" else None
        prefab.write_text(json.dumps(data,ensure_ascii=False),encoding="utf-8");before=prefab.read_bytes()
        report=preview.render(prefab,attempt,"gpu")
        point=next(e for e in report["events"] if e["op"]=="preview-checkpoint")
        assert point["textBackend"]=="native" and not point["skiaLoaded"],point
        assert point["renderer"]=="gpu" and not point["gpuFallback"],point
        pixels=Image.open(preview.OUT/(attempt+".png")).convert("RGBA")
        for name in ("text","rich"):
            x,y,_=cells[name]
            assert pixels.crop((x-80,y-40,x+80,y+40)).getchannel("A").getextrema()[1]>128,(attempt,name)
        assert not list(root.rglob("libSkiaSharp.dll"))
        assert prefab.read_bytes()==before
    assert (preview.OUT/"system.png").read_bytes()==(preview.OUT/"system_again.png").read_bytes()
    assert (preview.OUT/"system.png").read_bytes()!=(preview.OUT/"ttf.png").read_bytes(),"explicit font did not change output"
    print("PASS standalone EXE: native system/TTF/RichText, GPU preview, no Skia load or extraction")


if __name__=="__main__":main()
