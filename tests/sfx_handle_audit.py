"""Observe real worker modules/open files. Access probes request handles but never write/delete data."""
import argparse
import ctypes
from ctypes import wintypes
import json
from pathlib import Path
import subprocess
import time
import psutil
import gui_inspector_edit as ui

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/sfx_handle_audit"
kernel = ctypes.WinDLL("kernel32", use_last_error=True)
kernel.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
                              wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
kernel.CreateFileW.restype = wintypes.HANDLE
kernel.CloseHandle.argtypes = [wintypes.HANDLE]


def access(path, rights):
    handle = kernel.CreateFileW(str(path), rights, 7, None, 3, 0, None)
    if handle == ctypes.c_void_p(-1).value:
        return ctypes.get_last_error()
    kernel.CloseHandle(handle)
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--client", type=Path, default=Path("G:/HD/sword3-products/client"))
    args = parser.parse_args()
    client = str(args.client.resolve()).lower() + "\\"
    source = OUT / "project/assets/Prefab/Audit.prefab"
    source.parent.mkdir(parents=True, exist_ok=True)
    source.write_text(json.dumps([
        {"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node("Audit", components=(2,)),
        {"__type__": "cc.SFX", "node": ui.ref(1), "_enabled": True,
         "pssPath": "data/public/TagEditor/Default.pss", "loop": True, "z": .5, "isPerspective": False}
    ]), encoding="utf-8")
    script = OUT / "script.json"
    script.write_text(json.dumps([{"frame": 8, "op": "wait", "ms": 5000},
                                  {"frame": 12, "op": "wait", "ms": 4000}]), encoding="utf-8")
    stdout = (OUT / "stdout.log").open("wb")
    stderr = (OUT / "stderr.log").open("wb")
    process = subprocess.Popen([
        str(ROOT / "gui_imgui/build/vk_ui_editor_debug.exe"), "--no-state", "--no-auto-index",
        "--prefab-root", str(source.parent), "--open", str(source), "--inspect-node", "1",
        "--sfx-root", str(args.client), "--sfx-play", "--shot", str(OUT / "audit.png"),
        "--shot-frames", "24", "--edit-script", str(script), "--edit-report", str(OUT / "gui.json")
    ], cwd=ROOT, stdout=stdout, stderr=stderr)
    originals, cached, files, dll_access = set(), set(), {}, {}
    deadline = time.monotonic() + 45
    try:
        while process.poll() is None:
            if time.monotonic() > deadline:
                raise TimeoutError("audit GUI did not finish")
            try:
                for child in psutil.Process(process.pid).children(recursive=True):
                    if "--sfx-worker" not in child.cmdline():
                        continue
                    for mapping in child.memory_maps():
                        name = mapping.path.lower()
                        if name.startswith(client) and name.endswith(".dll"):
                            originals.add(mapping.path)
                        if "\\vk_ui_editor\\cache\\sfx\\" in name and name.endswith(".dll"):
                            cached.add(mapping.path)
                    for file in child.open_files():
                        if file.path.lower().startswith(client):
                            files[file.path] = {"writeError": access(file.path, 0x40000000),
                                                "deleteError": access(file.path, 0x10000)}
                    if cached:
                        for name in ("KG3DEngineDX11EX64.dll", "KG3DEngineAdapterX64.dll"):
                            path = args.client / "bin64" / name
                            dll_access[name] = {"writeError": access(path, 0x40000000),
                                                "deleteError": access(path, 0x10000)}
            except (psutil.NoSuchProcess, psutil.AccessDenied):
                pass
            time.sleep(.15)
        assert process.returncode == 0, process.returncode
    finally:
        if process.poll() is None:
            process.kill()
        process.wait()
        stdout.close()
        stderr.close()
    report = {"originalDlls": sorted(originals), "cachedDlls": sorted(cached),
              "originalDllAccess": dll_access, "clientOpenFiles": files}
    (OUT / "handles.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    state = json.loads((OUT / "gui.json").read_text(encoding="utf-8"))["sfx"]
    assert state["hasFrame"] and not state["error"], state
    assert cached and not originals, report
    print(json.dumps({"cachedDllCount": len(cached), "originalDllCount": len(originals),
                      "originalDllAccess": dll_access, "clientOpenFiles": files}, ensure_ascii=False))
    print("PASS native worker module isolation; remaining client file handles recorded")


if __name__ == "__main__":
    main()
