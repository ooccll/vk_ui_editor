"""Prepare optional native SFX SDK headers without modifying the engine checkout.

The generated header is a build artifact. Only incomplete enum declarations and an
unused sound interface include are adapted for Clang; struct/vtable layouts are kept.
"""
import os
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
DEFAULT_ENGINE = Path("J:/Sword3_Classic_Code/Sword3_Classic/Source/KG3DEngineDX11")


def main():
    engine = Path(os.environ.get("PREFAB_ENGINE_SOURCE", DEFAULT_ENGINE))
    publish = engine / "KG3DEngineE/Publish/Include"
    reflection = engine / "DevEnv/Publish/CppReflection"
    out = ROOT / "build/sfx_sdk"
    out.mkdir(parents=True, exist_ok=True)
    flags = out / "flags.rsp"
    original = publish / "KG3D_Interface.h"
    if not original.is_file() or not (reflection / "reflection/ObjectMacros.h").is_file():
        flags.write_text("", encoding="utf-8")
        print("[sfx] native SDK unavailable; isolated preview remains available")
        return
    raw = original.read_bytes()
    try:
        text = raw.decode("utf-8-sig")
    except UnicodeDecodeError:
        text = raw.decode("gb18030", errors="replace")
    text = text.replace('#include "KG3D_SoundShellInterface.h"', 'struct IKG3DSoundShell;')
    for name in ("EnuFaceMeshType", "KG3D_GEOMETRY_MODEL_TYPE", "KG3D_HIDEMESH_TYPE"):
        text = text.replace(f"enum {name};", f"enum {name} : int;")
    (out / "native_engine_api.h").write_text(text, encoding="utf-8")
    flags.write_text('\n'.join([
        '-DPREFAB_NATIVE_SFX_SDK=1',
        f'-I"{out.as_posix()}"', f'-I"{publish.as_posix()}"', f'-I"{reflection.as_posix()}"',
    ]) + '\n', encoding="utf-8")
    print(f"[sfx] SDK: {publish}")


if __name__ == "__main__":
    main()
