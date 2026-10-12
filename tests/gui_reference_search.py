"""Exercise reference search memory through real ImGui inputs and isolated files."""
import argparse
import json
import os
import shutil
from pathlib import Path

from PIL import Image
import gui_inspector_edit as ui


CLIP_A = "40000000-0000-4000-8000-000000000001"
CLIP_B = "40000000-0000-4000-8000-000000000002"
FONT = "50000000-0000-4000-8000-000000000001"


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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor.exe")
    args = parser.parse_args()
    data = setup()

    def run(name, actions, frames=96, scale=1):
        result, before, after = ui.run(args.exe, name, actions, frames=frames, data=data, scale=scale)
        assert before == after, name
        return result

    opened = open_field(2, "13:/_defaultClip", 0)
    searched = opened + ui.text_edit(32, "reference-search", "Jump", enter=False)

    def filtered(result):
        assert result["picker"]["open"] and result["picker"]["search"] == "Jump", result["picker"]
        assert "asset-choice:" + CLIP_B in result["controls"]
        assert "asset-choice:" + CLIP_A not in result["controls"]
        assert not result["pickerPreview"]["active"]
        assert "reference-preview" not in result["controls"]
        choices, log = result["controls"]["reference-choices"], result["controls"]["reference-log"]
        assert abs(choices[0] - log[0]) < 1 and abs(choices[2] - log[2]) < 1, (choices, log)
        assert choices[3] < log[1] < log[3] <= result["controls"]["reference-confirm"][1]

    for scale in [1, 1.5, 2]:
        filtered(run(f"full_width_{scale}", searched, scale=scale))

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
        filtered(reopened)
        if close == "confirm":
            reset = run("undo_keeps_search", actions + [{"frame": 60, "op": "undo"}] +
                        open_field(66, "13:/_defaultClip", 0))
            filtered(reset)
            assert not reset["dirty"] and reset["document"][13]["_defaultClip"] == {"__uuid__": CLIP_A}

    canceled = searched + ui.click(48, "reference-close")
    shared = run("same_type_other_field", canceled + open_field(56, "13:/_clips/0", 0))
    filtered(shared)
    cleared = run("clear_stays_empty", canceled + open_field(56, "13:/_defaultClip", 0) +
                  ui.click(66, "reference-search-clear") + ui.click(70, "reference-close") +
                  open_field(76, "13:/_defaultClip", 0))
    assert cleared["picker"]["search"] == "" and cleared["picker"]["open"]
    assert all("asset-choice:" + uuid in cleared["controls"] for uuid in [CLIP_A, CLIP_B])

    # A fresh Inspector in another page shares the same process-local search record.
    page = run("new_page_shares_search", canceled + [{"frame": 54, "op": "new-tab",
                    "path": str(ui.PREFABS / "Working.prefab")}, {"frame": 60, "op": "inspect", "id": 1}] +
               open_field(64, "13:/_defaultClip", 0))
    filtered(page)
    assert page["activeWorkspace"] == 2

    # Start a fresh process: no previous run's search survives.
    fresh = run("fresh_process_empty", opened)
    assert fresh["picker"]["open"] and fresh["picker"]["search"] == ""

    for kind, field, scroll, query in [("sprite", "12:/_spriteFrame:choose", 4000, "SearchSprite"),
                                      ("font", "2:/_N$file", 650, "SearchFont"),
                                      ("node", "4:/animNode:choose", 2700, "Secondary")]:
        other_open = canceled + open_field(56, field, scroll)
        other = run(kind + "_isolated", other_open, frames=120)
        assert other["picker"]["open"] and other["picker"]["search"] == "", other["picker"]
        if kind != "node":
            assert "reference-preview" in other["controls"]
        other_search = other_open + ui.text_edit(76, "reference-search", query, enter=False) + ui.click(88, "reference-close")
        restored = run(kind + "_reopen", other_search + open_field(94, field, scroll), frames=145)
        assert restored["picker"]["open"] and restored["picker"]["search"] == query
        restored_animation = run(kind + "_back_to_animation", other_search +
                                  open_field(94, "13:/_defaultClip", 0), frames=145)
        filtered(restored_animation)

    print("PASS reference search memory, full-width layout and independent previews")


if __name__ == "__main__":
    main()
