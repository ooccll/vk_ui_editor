"""Preview-only Layout participation and the real tree reset icon."""
import argparse
import os

import gui_inspector_edit as ui
from gui_workspace_tabs import click
from gui_node_search import search
from gui_list_view import hover_click
from PIL import Image
from layout_component_parity import fixture, node, ref


def checkpoint(frame):
    return {"frame": frame, "op": "tree-checkpoint"}


def points(report):
    return [e for e in report["events"] if e["op"] == "tree-checkpoint"]


def nodes(report):
    result = {}

    def walk(n):
        result[n["itemIndex"]] = n
        for child in n.get("children", []):
            walk(child)

    walk(report["skeleton"])
    return result


def size(report, node_id, axis):
    return nodes(report)[node_id]["bounds"][axis]


def same(actual, expected):
    assert abs(actual - expected) < 0.001, (actual, expected)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_layout_visibility"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(ui.OUT / "bridge")

    def run(name, data, actions=(), changed=False, scale=1):
        actions = click(2, "node-expand-all") + list(actions)
        report, before, after = ui.run(args.exe, name, actions=actions, data=data,
                                      inspect=None, frames=max(a["frame"] for a in actions) + 8, scale=scale)
        assert before == after, "Preview wrote the prefab"
        if not changed:
            assert report["document"] == data and not report["dirty"]
            assert not report["canUndo"] and not report["canRedo"]
        # Temporary activation must be restored before publishing the tree.
        for index, n in nodes(report).items():
            if index >= 0:
                assert n["active"] == report["document"][index]["_active"]
        return report

    # NONE/HORIZONTAL/VERTICAL/GRID: inactive container becomes laid out, hiding
    # one child shrinks it, and reset returns to the serialized inactive geometry.
    for kind, axis, shown_size, hidden_size in ((0, "width", 190, 125),
                                               (1, "width", 160, 105),
                                               (2, "height", 74, 57),
                                               (3, "height", 57, 40)):
        data = fixture(kind, resize=1, width=110, height=100,
                       children=[("A", -60, 0, 30, 10), ("B", 0, 0, 40, 10), ("C", 60, 0, 50, 10)])
        data[1]["_active"] = False
        r = run(f"layout_{kind}", data, [checkpoint(6)] + click(10, "visibility:1") +
                [checkpoint(15)] + click(19, "visibility:4") + [checkpoint(24)] +
                click(28, "node-reset-visibility") + [checkpoint(33)])
        original, shown, hidden, reset = points(r)
        same(size(shown, 1, axis), shown_size)
        same(size(hidden, 1, axis), hidden_size)
        same(size(reset, 1, axis), size(original, 1, axis))
        assert not shown["skeleton"]["active"]
        assert shown["tree"]["previewVisible"]["1"]
        assert not reset["tree"]["previewVisible"]["1"]
        assert not reset["tree"]["hiddenPreviewNodes"] and not reset["tree"]["forcedVisiblePreviewNodes"]
        assert reset["revision"] == original["revision"]
        if kind == 1:
            same(nodes(hidden)[3]["bounds"]["left"] - nodes(hidden)[2]["bounds"]["left"], 35)

    # Active children hidden in preview remain active in the document. No children
    # means the existing empty-layout rule (serialized size), not a new zero size.
    data = fixture(1, resize=1)
    r = run("all_hidden_and_reset", data, click(7, "visibility:2") + click(12, "visibility:3") +
            [checkpoint(17)] + click(21, "node-reset-visibility") + [checkpoint(26)])
    empty, reset = points(r)
    same(size(empty, 1, "width"), 300)
    same(size(reset, 1, "width"), 105)
    assert all(n["active"] for n in nodes(empty).values())

    data = fixture(1, resize=1)
    data[3]["_active"] = False
    r = run("inactive_child_excluded", data, [checkpoint(7)] + click(11, "visibility:3") +
            [checkpoint(16)] + click(20, "node-reset-visibility") + [checkpoint(25)])
    original, shown, reset = points(r)
    same(size(original, 1, "width"), 70)
    same(size(shown, 1, "width"), 105)
    same(size(reset, 1, "width"), 70)

    data[4]["_enabled"] = False
    r = run("disabled_layout", data, click(7, "visibility:3"))
    same(size(r, 1, "width"), 300)

    # Showing a leaf also reveals its inactive ancestors. Nested Layout must see
    # the inner container's final size, and must reflow again after a child edit.
    data = [{"__type__": "cc.Prefab", "data": ref(1)},
            node("Root", children=(2, 3), components=(6,), width=500, height=100),
            node("Inner", parent=1, children=(4, 5), components=(7,), width=200, height=40),
            node("Sibling", parent=1, width=20, height=10),
            node("Leaf", parent=2, width=30, height=10),
            node("Leaf2", parent=2, width=40, height=10),
            {"__type__": "cc.Layout", "node": ref(1), "_enabled": True, "_N$layoutType": 1, "_resize": 1},
            {"__type__": "cc.Layout", "node": ref(2), "_enabled": True, "_N$layoutType": 1, "_resize": 1}]
    data[2]["_active"] = False
    r = run("nested_and_child_resize", data, click(7, "visibility:4") + [checkpoint(12),
            {"frame": 16, "op": "set", "id": 4, "path": "/_contentSize/width", "value": 80}, checkpoint(21)] +
            click(25, "visibility:2") + [checkpoint(30)] + click(34, "node-reset-visibility") + [checkpoint(39)], changed=True)
    shown, resized, hidden, reset = points(r)
    same(size(shown, 2, "width"), 70)
    same(size(shown, 1, "width"), 90)
    same(size(resized, 2, "width"), 120)
    same(size(resized, 1, "width"), 140)
    same(size(hidden, 1, "width"), 20)
    same(size(reset, 1, "width"), 20)
    assert resized["revision"] == hidden["revision"] == reset["revision"]
    assert r["canUndo"] and not r["canRedo"]

    # Auto-sized text is measured before the forced-visible Layout is applied.
    data = fixture(1, resize=1)
    data[1]["_active"] = False
    data[2]["_components"] = [ref(5)]
    data.append(ui.label(2, "A"))
    r = run("text_resize", data, click(7, "visibility:1") + [checkpoint(12),
            {"frame": 16, "op": "set", "id": 5, "path": "/_string", "value": "Much longer text"}, checkpoint(21)], changed=True)
    first, second = points(r)
    assert size(second, 2, "width") > size(first, 2, "width")
    same(size(second, 1, "width") - size(first, 1, "width"),
         size(second, 2, "width") - size(first, 2, "width"))

    # Reset uses current Active, retains filtering/selection/expansion, and affects
    # nodes outside the filter too. Check the actual toolbar at three UI scales.
    for scale in (1, 1.5, 2):
        data = fixture(1, resize=1)
        data[3]["_active"] = False
        r = run(f"reset_filtered_{scale}", data, click(7, "visibility:2") + click(12, "visibility:3") +
                search(18, "A") + [checkpoint(27)] + click(31, "node-reset-visibility") + [checkpoint(36)], scale=scale)
        before, reset = points(r)
        for field in ("query", "open", "selected", "selectedNodes"):
            assert before["tree"][field] == reset["tree"][field], field
        assert reset["tree"]["query"] == "A"
        assert reset["tree"]["previewVisible"]["2"] and not reset["tree"]["previewVisible"]["3"]
        same(size(reset, 1, "width"), 70)
        collapse = r["controls"]["node-collapse-all"]
        button = r["controls"]["node-reset-visibility"]
        assert button[0] >= collapse[2] and button[1] == collapse[1]
        same(button[2] - button[0], collapse[2] - collapse[0])

    data = fixture(1, resize=1)
    r = run("reset_current_active", data, [{"frame": 7, "op": "set", "id": 3, "path": "/_active", "value": False}] +
            click(12, "visibility:3") + [checkpoint(17)] + click(21, "node-reset-visibility") + [checkpoint(26)], changed=True)
    shown, reset = points(r)
    assert shown["tree"]["previewVisible"]["3"] and not reset["tree"]["previewVisible"]["3"]
    assert shown["document"] == reset["document"] and shown["revision"] == reset["revision"]
    same(size(reset, 1, "width"), 70)

    r = run("reset_workspace_isolation", fixture(1, resize=1), click(7, "visibility:2") + [
            {"frame": 12, "op": "new-tab", "path": str(ui.PREFABS / "Working.prefab")}] +
            click(18, "node-expand-all") + click(23, "visibility:3") + click(28, "node-reset-visibility") + [checkpoint(33),
            {"frame": 37, "op": "activate-tab", "tab": 1}, checkpoint(42)])
    second, first = points(r)
    assert second["tree"]["hiddenPreviewNodes"] == []
    assert first["tree"]["hiddenPreviewNodes"] == [2]
    same(size(second, 1, "width"), 105)
    same(size(first, 1, "width"), 60)

    reference = ui.OUT / "reference.png"
    Image.new("RGBA", (40, 20), (30, 130, 230, 255)).save(reference)
    r = run("reset_preserves_reference", fixture(1, resize=1), [
            {"frame": 7, "op": "reference-file-choice", "path": str(reference)}] +
            hover_click(11, "node:2", button=1) + click(16, "node-create-reference") +
            click(22, "visibility:-2") + click(27, "visibility:3") +
            click(32, "node-reset-visibility"))
    assert len(r["temporaryReferences"]) == 1 and not r["temporaryReferences"][0]["visible"]
    assert not r["nodeTree"]["hiddenPreviewNodes"] and not r["nodeTree"]["forcedVisiblePreviewNodes"]
    print("PASS preview Layout visibility and reset icon")


if __name__ == "__main__":
    main()
