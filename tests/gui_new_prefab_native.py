"""Exercise the real Windows save dialog without global keyboard or mouse input."""
import argparse
import ctypes
from ctypes import wintypes
import json
from pathlib import Path
import subprocess
import time

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_new_prefab_native"
CALLBACK = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
USER = ctypes.WinDLL("user32", use_last_error=True)
USER.EnumWindows.argtypes = [CALLBACK, wintypes.LPARAM]
USER.EnumChildWindows.argtypes = [wintypes.HWND, CALLBACK, wintypes.LPARAM]
USER.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
USER.GetClassNameW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
USER.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
USER.GetDlgCtrlID.argtypes = [wintypes.HWND]
USER.IsWindow.argtypes = [wintypes.HWND]
USER.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
USER.SendMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
USER.SendMessageW.restype = ctypes.c_ssize_t


def caption(window):
    value = ctypes.create_unicode_buffer(2048)
    USER.GetWindowTextW(window, value, len(value))
    return value.value


def children(window):
    result = []
    USER.EnumChildWindows(window, CALLBACK(lambda child, _: result.append(child) or True), 0)
    return result


def class_name(window):
    value = ctypes.create_unicode_buffer(128)
    USER.GetClassNameW(window, value, len(value))
    return value.value


def wait_for(find, process):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        result = find()
        if result:
            return result
        assert process.poll() is None, "tool exited before dialog interaction"
        time.sleep(0.05)
    raise AssertionError("native dialog/control did not appear")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe
    prefabs = OUT / "中文工程/assets/Prefab"
    prefabs.mkdir(parents=True, exist_ok=True)

    def run(name, save=False, existing=False, accept=True):
        target = prefabs / (name + ".prefab")
        target.unlink(missing_ok=True)
        if existing:
            target.write_text("existing bytes", encoding="utf-8")
        script, report = OUT / (name + "_script.json"), OUT / (name + ".json")
        script.write_text(json.dumps([
            {"frame": 3, "op": "key", "key": "ctrl+n", "down": True},
            {"frame": 4, "op": "key", "key": "ctrl+n", "down": False},
            {"frame": 8, "op": "key", "key": "ctrl+s", "down": True},
            {"frame": 9, "op": "key", "key": "ctrl+s", "down": False},
        ]), encoding="utf-8")
        process = subprocess.Popen([str(exe), "--no-state", "--no-auto-index", "--ui-scale", "1",
            "--prefab-root", str(prefabs), "--shot", str(OUT / (name + ".png")), "--shot-frames", "30",
            "--edit-script", str(script), "--edit-report", str(report)], cwd=ROOT,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        try:
            def windows():
                result = []
                def visit(window, _):
                    pid = wintypes.DWORD()
                    USER.GetWindowThreadProcessId(window, ctypes.byref(pid))
                    if pid.value == process.pid:
                        result.append(window)
                    return True
                USER.EnumWindows(CALLBACK(visit), 0)
                return result
            dialog = wait_for(lambda: next((window for window in windows() if caption(window) == "保存预制文件"), None), process)
            editor = wait_for(lambda: next((child for child in children(dialog)
                if class_name(child) == "Edit" and USER.GetDlgCtrlID(child) == 1001), None), process)
            def read_filename():
                value = ctypes.create_unicode_buffer(2048)
                USER.SendMessageW(editor, 0x000D, len(value), ctypes.cast(value, ctypes.c_void_p).value)
                return value.value
            assert wait_for(read_filename, process) == "未命名 1.prefab"
            if save:
                # Omitting the suffix exercises the real dialog's default extension.
                value = ctypes.create_unicode_buffer(str(target.with_suffix("")))
                USER.SendMessageW(editor, 0x000C, 0, ctypes.cast(value, ctypes.c_void_p).value)
                USER.PostMessageW(dialog, 0x0111, 1, 0)
                if existing:
                    confirmation = wait_for(lambda: next((window for window in windows()
                        if window != dialog and any(class_name(child) == "Button" and
                            (USER.GetDlgCtrlID(child) == 6 or "&Y" in caption(child)) for child in children(window))), None), process)
                    # Shell's overwrite prompt is a TaskDialog; its visual buttons have ID 0.
                    USER.PostMessageW(confirmation, 0x0400 + 102, 6 if accept else 7, 0)
                    if not accept:
                        wait_for(lambda: not USER.IsWindow(confirmation), process)
                        USER.PostMessageW(dialog, 0x0111, 2, 0)
            else:
                USER.PostMessageW(dialog, 0x0111, 2, 0)
            output = process.communicate(timeout=15)[0]
            assert process.returncode == 0 and report.exists(), output.decode("utf-8", errors="replace")
            data = json.loads(report.read_text(encoding="utf-8"))
            if save and accept:
                assert Path(data["current"]) == target and not data["dirty"]
                assert json.loads(target.read_text(encoding="utf-8"))[1]["_name"] == "NewPrefab"
            else:
                assert not data["current"] and data["dirty"]
                assert (target.read_text(encoding="utf-8") == "existing bytes") if existing else not target.exists()
            print("PASS native", name)
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()

    run("取消")
    run("默认扩展名", save=True)
    run("取消覆盖", save=True, existing=True, accept=False)
    run("确认覆盖", save=True, existing=True)


if __name__ == "__main__":
    main()
