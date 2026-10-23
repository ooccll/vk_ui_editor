"""Measure real WM_CLOSE with copied session settings, without GUI test-mode shortcuts.

The editor still performs its normal asset synchronization. Pass a disposable
project state when testing file mutations; only the session JSON is isolated here.
"""
import argparse
import ctypes as c
from ctypes import wintypes as w
import json
import os
from pathlib import Path
import statistics
import subprocess
import time
import uuid

ROOT = Path(__file__).resolve().parents[1]
USER = c.WinDLL("user32", use_last_error=True)
CALLBACK = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
USER.EnumWindows.argtypes = [CALLBACK, w.LPARAM]
USER.GetWindowThreadProcessId.argtypes = [w.HWND, c.POINTER(w.DWORD)]
USER.GetClassNameW.argtypes = [w.HWND, w.LPWSTR, c.c_int]
USER.SendMessageTimeoutW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM,
                                    w.UINT, w.UINT, c.POINTER(c.c_size_t)]
USER.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
USER.IsWindow.argtypes = [w.HWND]


def ready_window(process, timeout=40):
    deadline = time.perf_counter() + timeout
    while process.poll() is None and time.perf_counter() < deadline:
        found = []

        @CALLBACK
        def visit(hwnd, _):
            pid = w.DWORD()
            USER.GetWindowThreadProcessId(hwnd, c.byref(pid))
            name = c.create_unicode_buffer(256)
            USER.GetClassNameW(hwnd, name, 256)
            if pid.value == process.pid and name.value == "prefab_gui_imgui":
                found.append(hwnd)
            return True

        USER.EnumWindows(visit, 0)
        if found:
            result = c.c_size_t()
            if USER.SendMessageTimeoutW(found[0], 0, 0, 0, 2, 100, c.byref(result)):
                return found[0]
        time.sleep(.01)
    raise RuntimeError(f"No responsive editor window: pid={process.pid}, exit={process.poll()}")


def measure(exe, config, output, delay):
    output.mkdir(parents=True)
    state = output / "state.json"
    state.write_text(json.dumps(config, ensure_ascii=False), encoding="utf-8")
    trace = output / "shutdown.json"
    env = dict(os.environ, PREFAB_PREVIEW_SHUTDOWN_TRACE=str(trace))
    startup = subprocess.STARTUPINFO()
    startup.dwFlags = subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 0  # Render normally without taking focus or covering the user's work.
    with (output / "process.log").open("wb") as log:
        process = subprocess.Popen([str(exe), "--state-file", str(state)], cwd=ROOT,
                                   env=env, startupinfo=startup, stdout=log, stderr=log)
        try:
            hwnd = ready_window(process)
            time.sleep(delay)
            started = time.perf_counter()
            if not USER.PostMessageW(hwnd, 0x10, 0, 0):
                raise c.WinError(c.get_last_error())
            window_ms = None
            while process.poll() is None:
                elapsed = time.perf_counter() - started
                if window_ms is None and not USER.IsWindow(hwnd):
                    window_ms = elapsed * 1000
                if elapsed > 40:
                    raise TimeoutError("Editor did not exit within 40 seconds")
                time.sleep(.005)
            duration = (time.perf_counter() - started) * 1000
            if process.returncode:
                raise RuntimeError(f"Editor exit code {process.returncode}")
        finally:
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=10)
    result = {"closeMs": round(duration, 2), "windowMs": round(window_ms or duration, 2)}
    if trace.exists():
        result["stages"] = json.loads(trace.read_text(encoding="utf-8"))
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor.exe")
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--state", type=Path, required=True)
    parser.add_argument("--repeats", type=int, default=5)
    parser.add_argument("--delays", default="0.3,8,20")
    parser.add_argument("--out", type=Path, default=ROOT / "tests/out/gui_shutdown" / uuid.uuid4().hex[:12])
    args = parser.parse_args()
    config = json.loads(args.state.read_text(encoding="utf-8-sig"))
    binaries = [("after", args.exe.resolve())]
    if args.baseline:
        binaries.insert(0, ("before", args.baseline.resolve()))
    rows = []
    for delay in map(float, args.delays.split(",")):
        for repeat in range(args.repeats):
            for label, exe in binaries:
                result = measure(exe, config, args.out / f"{label}_{delay}_{repeat}", delay)
                result.update(version=label, delay=delay, repeat=repeat)
                rows.append(result)
                (args.out / "measurements.json").write_text(json.dumps(rows, ensure_ascii=False, indent=2), encoding="utf-8")
                print(json.dumps({k: v for k, v in result.items() if k != "stages"}), flush=True)
    summaries = []
    for label, _ in binaries:
        for delay in sorted({r["delay"] for r in rows}):
            values = [r["closeMs"] for r in rows if r["version"] == label and r["delay"] == delay]
            summaries.append({"version": label, "delay": delay, "medianMs": statistics.median(values), "maxMs": max(values)})
    (args.out / "summary.json").write_text(json.dumps(summaries, indent=2), encoding="utf-8")
    print(json.dumps(summaries, indent=2), flush=True)
    print("Reports:", args.out, flush=True)


if __name__ == "__main__":
    main()
