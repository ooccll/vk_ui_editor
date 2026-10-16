"""右键菜单把节点子树另存为独立 prefab，并留在当前分页定位结果。"""
import argparse
import ctypes
import json
from contextlib import contextmanager
from pathlib import Path

import gui_inspector_edit as ui
from gui_list_view import hover_click


@contextmanager
def deny_replace(path):
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateFileW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_uint32,
                                   ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p]
    kernel.CreateFileW.restype = ctypes.c_void_p
    kernel.CloseHandle.argtypes = [ctypes.c_void_p]
    handle = kernel.CreateFileW(str(path), 0x80000000, 1, None, 3, 0, None)
    assert handle != ctypes.c_void_p(-1).value, ctypes.get_last_error()
    try:
        yield
    finally:
        kernel.CloseHandle(handle)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_node_save_prefab"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    source = ui.PREFABS / "Working.prefab"
    target = ui.PREFABS / "Hidden.prefab"
    data = ui.widget_fixture()
    source.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
    original = source.read_bytes()
    import subprocess

    def run(name, actions, frames, scale=1):
        script = ui.OUT / (name + "_script.json")
        report = ui.OUT / (name + ".json")
        script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
        command = [str(args.exe), "--prefab-root", str(ui.PREFABS), "--open", str(source),
                   "--inspect-node", "1", "--no-state", "--no-auto-index", "--ui-scale", str(scale),
                   "--shot", str(ui.OUT / (name + ".png")), "--shot-frames", str(frames),
                   "--edit-script", str(script), "--edit-report", str(report)]
        process = subprocess.run(command, cwd=ui.ROOT, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, timeout=90)
        assert process.returncode == 0 and report.exists(), process.stdout.decode("utf-8", errors="replace")
        result = json.loads(report.read_text(encoding="utf-8"))
        assert not [event for event in result["events"] if event.get("error")], result["events"]
        return result

    for scale in (1, 1.5, 2):
        layout = run("menu_layout_" + str(scale), [*hover_click(3, "back"), *hover_click(7, "node-arrow:1"),
                                                    *hover_click(13, "node:6", button=1)], 22, scale)
        assert layout["controls"]["node-create"][3] <= layout["controls"]["node-save-prefab"][1]
        assert layout["controls"]["node-save-prefab"][3] <= layout["controls"]["node-create-separator"][1]
    target.unlink(missing_ok=True)
    result = run("save", [{"frame": 8, "op": "save-dialog", "path": str(target)},
                           *hover_click(3, "back"), *hover_click(7, "node-arrow:1"),
                           *hover_click(13, "node:6", button=1), *hover_click(18, "node-save-prefab")], 48)
    assert source.read_bytes() == original
    assert target.exists(), "导出文件未生成"
    exported = json.loads(target.read_text(encoding="utf-8"))
    assert exported[0]["__type__"] == "cc.Prefab" and exported[0]["data"] == {"__id__": 1}
    assert exported[1]["__type__"] == "cc.Node" and exported[1]["_name"] == "Hidden"
    assert exported[1]["_parent"] is None
    child_id = exported[1]["_children"][0]["__id__"]
    assert exported[child_id]["_name"] == "Secondary" and exported[child_id]["_parent"] == {"__id__": 1}
    assert all(obj.get("__type__") == "cc.PrefabInfo" and obj["root"] == {"__id__": 1}
               for obj in exported if obj.get("__type__") == "cc.PrefabInfo")
    assert len(result["workspaces"]) == 1 and Path(result["current"]).resolve() == source.resolve()
    page = result["workspaces"][0]
    assert Path(page["results"][page["list_selection"]]).resolve() == source.resolve()

    target_before_lock = target.read_bytes()
    with deny_replace(target):
        locked = run("locked_target", [{"frame": 8, "op": "save-dialog", "path": str(target), "overwrite": True},
                                       *hover_click(3, "back"), *hover_click(7, "node-arrow:1"),
                                       *hover_click(13, "node:6", button=1),
                                       *hover_click(18, "node-save-prefab")], 48)
    assert locked["saveErrorPopup"] and "目标文件正被其他程序占用" in locked["saveError"]
    assert "save-error-ok" in locked["controls"]
    assert any("另存节点失败" in line and "目标文件正被其他程序占用" in line for line in locked["log"])
    assert len(locked["workspaces"]) == 1 and target.read_bytes() == target_before_lock

    closed = run("error_dialog_close", [{"frame": 8, "op": "save-dialog", "error": "模拟保存失败"},
                                         *hover_click(3, "back"), *hover_click(7, "node-arrow:1"),
                                         *hover_click(13, "node:6", button=1),
                                         *hover_click(18, "node-save-prefab"),
                                         *hover_click(32, "save-error-ok")], 44)
    assert not closed["saveErrorPopup"] and closed["saveError"] == ""
    print("All node save-as-prefab GUI checks passed.")


if __name__ == "__main__":
    main()
