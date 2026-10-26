"""Verify real menu/keyboard launches against isolated, harmless game executables."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import time

from gui_inspector_edit import fixture, tree_rename
from gui_list_view import hover_click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "gui_run_game"
PRODUCTS = [OUT / "产品甲 空格", OUT / "产品乙"]
SOURCES = [p / "tools" / "CocosCreator" / "工程" / "assets" / "Prefab" / "Test.prefab" for p in PRODUCTS]
GAMES = [p / "client" / "bin64_m" / "JX3ClientX3DX64.exe" for p in PRODUCTS]
MARKERS = [p.parent / "launches.txt" for p in GAMES]


def key(frame, name="f5", release=None):
    return [{"frame": frame, "op": "key", "key": name, "down": True},
            {"frame": release if release is not None else frame + 1,
             "op": "key", "key": name, "down": False}]


def run(exe, name, actions, expected=(1, 0), frames=64):
    for marker in MARKERS:
        marker.unlink(missing_ok=True)
    originals = [p.read_bytes() for p in SOURCES]
    script, report = OUT / (name + "_script.json"), OUT / (name + ".json")
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    result = subprocess.run([
        str(exe), "--no-auto-index", "--no-state", "--prefab-root", str(SOURCES[0].parent),
        "--open", str(SOURCES[0]), "--shot", str(OUT / (name + ".png")),
        "--shot-frames", str(frames), "--edit-script", str(script), "--edit-report", str(report),
    ], cwd=ROOT, capture_output=True, timeout=90)
    assert result.returncode == 0, (name, result.stdout, result.stderr)
    data = json.loads(report.read_text(encoding="utf-8"))
    assert not [e for e in data["events"] if e.get("error")], (name, data["events"])
    deadline = time.monotonic() + 3
    while True:
        launches = [p.read_text(encoding="utf-8").splitlines() if p.exists() else [] for p in MARKERS]
        if all(len(rows) >= count for rows, count in zip(launches, expected)) or time.monotonic() >= deadline:
            break
        time.sleep(0.05)
    assert tuple(map(len, launches)) == expected, (name, launches, data["log"])
    for game, rows in zip(GAMES, launches):
        for row in rows:
            argc, cwd = row.split("|", 1)
            assert argc == "1" and Path(cwd) == game.parent, (name, row)
    assert [p.read_bytes() for p in SOURCES] == originals, name + ": prefab saved unexpectedly"
    print("PASS", name, flush=True)
    return data


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui" / "build" / "vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe.resolve()
    OUT.mkdir(parents=True, exist_ok=True)
    helper = OUT / "launch_probe.c"
    helper.write_text(r'''
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPSTR command, int show) {
    wchar_t cwd[32768];
    char utf8[131072];
    if (!GetCurrentDirectoryW(32768, cwd)) return 1;
    if (!WideCharToMultiByte(CP_UTF8, 0, cwd, -1, utf8, sizeof(utf8), NULL, NULL)) return 2;
    int argc = 0;
    LPWSTR *args = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!args) return 3;
    LocalFree(args);
    FILE *f = fopen("launches.txt", "ab");
    if (!f) return 4;
    fprintf(f, "%d|%s\n", argc, utf8);
    return fclose(f);
}
''', encoding="utf-8")
    probe = OUT / "launch_probe.exe"
    subprocess.run(["zig", "cc", "-target", "x86_64-windows-gnu", str(helper),
                    "-lshell32", "-Wl,--subsystem,windows", "-o", str(probe)], check=True, timeout=120)
    for source, game in zip(SOURCES, GAMES):
        source.parent.mkdir(parents=True, exist_ok=True)
        source.write_text(json.dumps(fixture(), ensure_ascii=False), encoding="utf-8")
        game.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(probe, game)

    menu = run(exe, "menu_display", hover_click(4, "menu-run"), (0, 0))
    assert "menu-run-game" in menu["controls"]
    assert menu["controls"]["menu-run"][2] <= menu["controls"]["menu-help"][0]
    run(exe, "menu_launch", hover_click(4, "menu-run") + hover_click(10, "menu-run-game"))
    run(exe, "f5_held", key(4, release=58))
    run(exe, "f5_twice", key(4) + key(16), (2, 0))
    run(exe, "input_focus", hover_click(4, "search-query") + key(10))
    for modifier in ["ctrl", "alt", "shift", "super"]:
        run(exe, "modified_" + modifier, key(3, modifier, 15) + key(7), (0, 0))
    run(exe, "popup_blocks_f5", hover_click(4, "menu-run") + key(10), (0, 0))
    run(exe, "project_switch", [
        {"frame": 2, "op": "new-tab", "path": str(SOURCES[1]), "root": str(SOURCES[1].parent)},
        *key(14), {"frame": 24, "op": "activate-tab", "tab": 1}, *key(34),
    ], (1, 1))
    dirty = run(exe, "unsaved_document", tree_rename(4, "node:1", "未保存名称") + key(24))
    assert dirty["dirty"] and not dirty["unsavedPopup"]

    # Keep the second product valid: failures must not fall back to its executable.
    GAMES[0].unlink()
    missing = run(exe, "missing_game", key(4), (0, 0))
    assert "文件不存在或无法访问" in missing["status"] and str(GAMES[0]) in missing["status"]
    assert missing["status"] in missing["log"]
    GAMES[0].write_bytes(b"invalid executable")
    try:
        failed = run(exe, "launch_failure", key(4), (0, 0))
        assert "运行游戏失败（错误码 " in failed["status"] and str(GAMES[0]) in failed["status"]
        assert failed["status"] in failed["log"]
    finally:
        shutil.copyfile(probe, GAMES[0])


if __name__ == "__main__":
    main()
