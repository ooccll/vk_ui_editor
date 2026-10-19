"""Exercise reference search history dropdown, per-open reset and persistence."""
import argparse
import json
import os
import shutil
import subprocess
from pathlib import Path

from PIL import Image
import gui_inspector_edit as ui


CLIP_A = "40000000-0000-4000-8000-000000000001"
CLIP_B = "40000000-0000-4000-8000-000000000002"
FONT = "50000000-0000-4000-8000-000000000001"
DATA = None


def setup():
    ui.OUT = ui.ROOT / "tests/out/gui_reference_search"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    settings = ui.PROJECT / "settings"
    settings.mkdir(exist_ok=True)
    (settings / "project.json").write_text("{}", encoding="utf-8")
    assets = ui.PROJECT / "assets"
    for name, uuid in [("Idle", CLIP_A), ("Jump", CLIP_B)]:
        clip = assets / (name + ".anim")
        clip.write_text(json.dumps({"__type__": "cc.AnimationClip", "_name": name,
                                   "_duration": 1, "sample": 60, "curveData": {}}), encoding="utf-8")
        clip.with_suffix(".anim.meta").write_text(json.dumps({"uuid": uuid, "importer": "animation-clip"}), encoding="utf-8")
    image = assets / "SearchSprite.png"
    Image.new("RGBA", (24, 16), (30, 180, 240, 255)).save(image)
    image.with_suffix(".png.meta").write_text(json.dumps({"uuid": ui.TEXTURE_UUID, "importer": "texture",
        "subMetas": {"SearchSprite": {"uuid": ui.INITIAL_SPRITE_UUID, "rawTextureUuid": ui.TEXTURE_UUID,
            "width": 24, "height": 16, "rawWidth": 24, "rawHeight": 16, "trimX": 0, "trimY": 0,
            "rotated": False, "sprite": "SearchSprite"}}}), encoding="utf-8")
    font = assets / "SearchFont.ttf"
    shutil.copy2(Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts/arial.ttf", font)
    font.with_suffix(".ttf.meta").write_text(json.dumps({"uuid": FONT, "importer": "ttf-font"}), encoding="utf-8")
    data = ui.fixture()
    data[2]["_N$file"] = {"__uuid__": FONT}
    data[2]["_isSystemFontUsed"] = False
    data[1]["_components"] = [ui.ref(13), ui.ref(2), ui.ref(4), ui.ref(12)]
    data.append({"__type__": "cc.Animation", "node": ui.ref(1), "_enabled": True,
                 "_defaultClip": {"__uuid__": CLIP_A}, "_clips": [{"__uuid__": CLIP_A}],
                 "playOnLoad": False, "playOnLoadDelay": -1, "playOnLoadDelayRandomMin": -1,
                 "playOnLoadDelayRandomMax": -1, "playOnVisible": False, "playOnVisibleDelay": -1,
                 "playOnVisibleDelayRandomMin": -1, "playOnVisibleDelayRandomMax": -1})
    return data


def open_field(frame, target, scroll):
    return [{"frame": frame, "op": "scroll", "y": scroll}] + ui.click(frame + 4, target)


def open_history(frame):
    return ui.click(frame, "reference-search-history")


def pick_history(frame, index=0):
    # 历史弹窗在点击的下一帧才绘制，选择项要留出帧间隔。
    return open_history(frame) + ui.click(frame + 8, "reference-search-history:%d" % index)


def all_choices(result):
    """搜索为空时，两个 AnimationClip 都应出现。"""
    assert result["picker"]["open"] and result["picker"]["search"] == "", result["picker"]
    for uuid in (CLIP_A, CLIP_B):
        assert "asset-choice:" + uuid in result["controls"], uuid


def filtered_jump(result):
    assert result["picker"]["open"] and result["picker"]["search"] == "Jump", result["picker"]
    assert "asset-choice:" + CLIP_B in result["controls"]
    assert "asset-choice:" + CLIP_A not in result["controls"]
    assert not result["pickerPreview"]["active"]
    assert "reference-preview" not in result["controls"]
    choices, log = result["controls"]["reference-choices"], result["controls"]["reference-log"]
    assert abs(choices[0] - log[0]) < 1 and abs(choices[2] - log[2]) < 1, (choices, log)
    assert choices[3] < log[1] < log[3] <= result["controls"]["reference-confirm"][1]


def run_state(exe, name, actions, state_file, frames=96):
    """与 ui.run 同构，但不带 --no-state，用来验证历史随 gui_state.json 跨进程保留。"""
    source = ui.PREFABS / "Working.prefab"
    source.write_text(json.dumps(DATA, ensure_ascii=False, indent=2), encoding="utf-8")
    script = ui.OUT / (name + "_script.json")
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    report = ui.OUT / (name + ".json")
    args = [str(exe), "--prefab-root", str(ui.PREFABS), "--no-auto-index", "--state-file", str(state_file),
            "--shot", str(ui.OUT / (name + ".png")), "--shot-frames", str(frames),
            "--edit-script", str(script), "--edit-report", str(report), "--open", str(source),
            "--inspect-node", "1", "--preview-state", json.dumps({"prefer_visible_renderable": True})]
    proc = subprocess.run(args, cwd=ui.ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    if proc.returncode or not report.exists():
        raise AssertionError(f"{name}: GUI failed {proc.returncode}: {proc.stdout.decode('utf-8', errors='replace')}")
    result = json.loads(report.read_text(encoding="utf-8"))
    assert not [e for e in result["events"] if e["error"]], (name, result["events"])
    return result


def main():
    global DATA
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    DATA = setup()

    def run(name, actions, frames=96, scale=1):
        result, before, after = ui.run(args.exe, name, actions, frames=frames, data=DATA, scale=scale)
        assert before == after, name
        return result

    opened = open_field(2, "13:/_defaultClip", 0)
    searched = opened + ui.text_edit(32, "reference-search", "Jump", enter=False)

    # 布局：带历史下拉的搜索行在多种缩放和窗口宽度下都不挤压结果区。
    for scale in [1, 1.5, 2]:
        filtered_jump(run(f"full_width_{scale}", searched, scale=scale))

    # 关闭后重开：搜索框不再恢复上次内容，历史词改从下拉框取回。
    for close in ["cancel", "confirm", "title"]:
        actions = searched + ui.click(48, "asset-choice:" + CLIP_B)
        if close == "title":
            # Click the native ImGui title-bar X using the recorded modal bounds.
            actions += [{"frame": 52, "op": "click", "target": "reference-window", "x": 0.985, "y": 0.023},
                        {"frame": 53, "op": "release", "target": "reference-window", "x": 0.985, "y": 0.023}]
        else:
            actions += ui.click(52, "reference-confirm" if close == "confirm" else "reference-close")
        closed = run("closed_" + close, actions, frames=60)
        assert not closed["picker"]["open"]
        assert closed["document"][13]["_defaultClip"] == {"__uuid__": CLIP_B if close == "confirm" else CLIP_A}
        reopened = run("reopen_" + close, actions + open_field(62, "13:/_defaultClip", 0))
        all_choices(reopened)
        picked = run("reopen_history_" + close,
                     actions + open_field(62, "13:/_defaultClip", 0) + pick_history(72), frames=110)
        filtered_jump(picked)
        if close == "confirm":
            reset = run("undo_keeps_empty_search", actions + [{"frame": 60, "op": "undo"}] +
                        open_field(66, "13:/_defaultClip", 0))
            all_choices(reset)
            assert not reset["dirty"] and reset["document"][13]["_defaultClip"] == {"__uuid__": CLIP_A}

    # 搜索框里清空后再关闭，不记入历史（下拉显示空占位）。
    canceled = searched + ui.click(48, "reference-close")
    cleared = run("clear_before_close_not_recorded",
                  open_field(2, "13:/_defaultClip", 0) +
                  ui.text_edit(32, "reference-search", "Idle", enter=False) +
                  ui.click(48, "reference-search-clear") + ui.click(52, "reference-close") +
                  open_field(58, "13:/_defaultClip", 0) + open_history(72), frames=110)
    assert cleared["picker"]["open"] and cleared["picker"]["search"] == ""
    assert "reference-search-history-empty" in cleared["controls"]
    assert "reference-search-history:0" not in cleared["controls"]

    # 新开页签的 Inspector 共享同一份进程内历史。
    page = run("new_page_shares_history", canceled + [{"frame": 54, "op": "new-tab",
                    "path": str(ui.PREFABS / "Working.prefab")}, {"frame": 60, "op": "inspect", "id": 1}] +
               open_field(64, "13:/_defaultClip", 0) + pick_history(74), frames=140)
    assert page["activeWorkspace"] == 2
    filtered_jump(page)

    # 全新进程：历史为空，搜索框也为空。
    fresh = run("fresh_process_empty", opened)
    all_choices(fresh)

    # 按引用类型分组：其它类型的历史不会串到 AnimationClip 下拉里，反之亦然。
    for kind, field, scroll, query in [("sprite", "12:/_spriteFrame:choose", 4000, "SearchSprite"),
                                      ("font", "2:/_N$file", 650, "SearchFont"),
                                      ("node", "4:/animNode:choose", 2700, "Secondary")]:
        other_open = canceled + open_field(56, field, scroll)
        other = run(kind + "_isolated", other_open, frames=120)
        assert other["picker"]["open"] and other["picker"]["search"] == "", other["picker"]
        if kind != "node":
            assert "reference-preview" in other["controls"]
        other_search = other_open + ui.text_edit(76, "reference-search", query, enter=False) + ui.click(88, "reference-close")
        reopened = run(kind + "_reopen_empty", other_search + open_field(94, field, scroll), frames=145)
        assert reopened["picker"]["open"] and reopened["picker"]["search"] == "", reopened["picker"]
        restored = run(kind + "_history_pick", other_search + open_field(94, field, scroll) + pick_history(104), frames=160)
        assert restored["picker"]["open"] and restored["picker"]["search"] == query, restored["picker"]
        back = run(kind + "_back_to_animation", other_search + open_field(94, "13:/_defaultClip", 0), frames=145)
        all_choices(back)

    # 跨进程持久化：第一个进程记录搜索词，第二个进程从 gui_state.json 读回。
    state_file = ui.OUT / "gui_state.json"
    if state_file.exists():
        state_file.unlink()
    run_state(args.exe, "persist_record",
              open_field(2, "13:/_defaultClip", 0) + ui.text_edit(32, "reference-search", "Jump", enter=False) +
              ui.click(48, "reference-close"), state_file, frames=70)
    assert state_file.exists() and "Jump" in state_file.read_text(encoding="utf-8"), "history not persisted"
    resumed = run_state(args.exe, "persist_reuse",
                        open_field(2, "13:/_defaultClip", 0) + pick_history(20), state_file, frames=80)
    filtered_jump(resumed)

    print("PASS reference search history dropdown, per-open reset and persistence")


if __name__ == "__main__":
    main()
