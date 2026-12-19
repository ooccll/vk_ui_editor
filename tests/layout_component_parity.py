"""Exercise the cc.Layout mode matrix through the production state pipeline."""
import argparse
import json
from pathlib import Path
import subprocess


ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "layout_component"


def ref(index):
    return {"__id__": index}


def node(name, parent=None, children=(), components=(), x=0, y=0, width=50, height=20, scale=1):
    return {
        "__type__": "cc.Node", "_name": name, "_objFlags": 0,
        "_parent": ref(parent) if parent is not None else None,
        "_children": [ref(index) for index in children], "_active": True,
        "_components": [ref(index) for index in components], "_opacity": 255,
        "_color": {"__type__": "cc.Color", "r": 255, "g": 255, "b": 255, "a": 255},
        "_contentSize": {"__type__": "cc.Size", "width": width, "height": height},
        "_anchorPoint": {"__type__": "cc.Vec2", "x": 0.5, "y": 0.5},
        "_trs": {"__type__": "TypedArray", "ctor": "Float64Array",
                 "array": [x, y, 0, 0, 0, 0, 1, scale, scale, 1]},
        "_eulerAngles": {"__type__": "cc.Vec3", "x": 0, "y": 0, "z": 0},
        "_skewX": 0, "_skewY": 0, "_is3DNode": False, "_groupIndex": 0,
        "groupIndex": 0, "_id": "",
    }


def fixture(layout_type, resize=0, start_axis=0, horizontal_direction=0,
            vertical_direction=1, width=300, height=100, children=None,
            cell=(40, 40)):
    children = children or [
        ("A", 0, 0, 40, 20), ("B", 0, 0, 30, 10),
    ]
    data = [{"__type__": "cc.Prefab", "data": ref(1)},
            node("Root", children=tuple(range(2, 2 + len(children))), components=(2 + len(children),),
                 width=width, height=height)]
    for index, (name, x, y, child_width, child_height) in enumerate(children, 2):
        data.append(node(name, parent=1, x=x, y=y, width=child_width, height=child_height))
    data.append({
        "__type__": "cc.Layout", "node": ref(1), "_enabled": True,
        "_resize": resize, "_N$layoutType": layout_type,
        "_N$cellSize": {"__type__": "cc.Size", "width": cell[0], "height": cell[1]},
        "_N$startAxis": start_axis, "_N$paddingLeft": 10, "_N$paddingRight": 20,
        "_N$paddingTop": 10, "_N$paddingBottom": 20, "_N$spacingX": 5,
        "_N$spacingY": 7, "_N$verticalDirection": vertical_direction,
        "_N$horizontalDirection": horizontal_direction, "_N$affectedByScale": False,
    })
    return data


def run(exe, name, data, folder=OUT):
    folder.mkdir(parents=True, exist_ok=True)
    prefab = folder / f"{name}.prefab"
    prefab.write_text(json.dumps(data), encoding="utf-8")
    result = subprocess.run([str(Path(exe).resolve()), "state", str(prefab)], cwd=ROOT,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, encoding="utf-8", timeout=30)
    assert result.returncode == 0, result.stdout
    state = json.loads(result.stdout)
    return {item["sourceId"]: item for item in state["nodes"]}


def position(nodes, source_id):
    return nodes[str(source_id)]["position"]


def size(nodes, source_id):
    return nodes[str(source_id)]["contentSize"]


def close(actual, expected, message):
    assert abs(actual - expected) < 1e-6, (message, actual, expected)


def add_component(data, source_id, component_type, **fields):
    data[source_id]["_components"].append(ref(len(data)))
    component = {"__type__": component_type, "node": ref(source_id), "_enabled": True, **fields}
    data.append(component)
    return component


def test_dx_arrangement(exe):
    project = OUT / "Tools/CocosCreator/project_hd"
    project.mkdir(parents=True, exist_ok=True)
    (project / "project.json").write_text('{"version":"2.4.9","ui_solution":"hd"}', encoding="utf-8")
    folder = project / "assets/Fixtures"

    data = fixture(1, horizontal_direction=2, children=[("A", 0, 3, 40, 20), ("B", 0, -6, 30, 10)])
    data[2]["_trs"]["array"][2] = 4
    data[2]["_trs"]["array"][7] = -2
    data[-1]["_N$affectedByScale"] = True
    centered = run(exe, "horizontal_center", data, folder)
    assert position(centered, 2) == {"x": -22.5, "y": 3, "z": 4}
    assert position(centered, 3) == {"x": 17.5, "y": -6, "z": 0}
    data[-1].update({"_N$horizontalDirection": 1, "_N$spacingModeX": 1})
    spaced = run(exe, "horizontal_rtl_around", data, folder)
    close(position(spaced, 2)["x"], 61.25, "RTL average distribution starts on the right")
    close(position(spaced, 3)["x"], -76.25, "RTL average distribution uses logical sizes")
    layout = next(c for c in spaced["1"]["components"] if c["type"] == "cc.Layout")
    assert layout["spacingModeX"] == 1
    legacy = run(exe, "vk_ignores_layout_spacing_mode", data)
    close(position(legacy, 2)["x"], 90, "VK retains fixed spacing and scale")
    close(position(legacy, 3)["x"], 30, "VK retains fixed spacing for following items")

    data = fixture(2, vertical_direction=2, width=120, height=200)
    centered = run(exe, "vertical_center", data, folder)
    close(position(centered, 2)["y"], 13.5, "vertical center starts at the top")
    close(position(centered, 3)["y"], -8.5, "vertical center keeps child order")
    data[-1].update({"_N$verticalDirection": 0, "_N$spacingModeY": 1})
    spaced = run(exe, "vertical_bottom_to_top_around", data, folder)
    close(position(spaced, 2)["y"], -36.75, "vertical average distribution from bottom")
    close(position(spaced, 3)["y"], 51.75, "vertical average distribution uses the configured gap")

    data = fixture(3, horizontal_direction=2, vertical_direction=2, width=110, height=100,
                   children=[("A", 0, 0, 30, 10), ("B", 0, 0, 40, 20), ("C", 0, 0, 50, 30),
                             ("Inactive", 0, 99, 400, 50)])
    data[5]["_active"] = False
    grid = run(exe, "horizontal_grid_center", data, folder)
    for index, (x, y) in enumerate([(-27.5, 28.5), (12.5, 23.5), (-5, -8.5), (0, 99)], 2):
        close(position(grid, index)["x"], x, "each horizontal grid row is centered")
        close(position(grid, index)["y"], y, "horizontal grid rows are centered as a block")
    data[-1]["_resize"] = 1
    grid = run(exe, "grid_center_container_resize", data, folder)
    assert size(grid, 1) == {"width": 110, "height": 87}

    data = fixture(3, start_axis=1, vertical_direction=2, width=200, height=100,
                   children=[("A", 0, 0, 30, 15), ("B", 0, 0, 40, 25), ("C", 0, 0, 20, 45)])
    data[-1]["_N$spacingModeX"] = 1
    grid = run(exe, "vertical_grid_around", data, folder)
    for index, (x, y) in enumerate([(-48.75, 21), (-43.75, -6), (43.75, 5)], 2):
        close(position(grid, index)["x"], x, "vertical grid distributes columns")
        close(position(grid, index)["y"], y, "vertical grid centers each column")

    data = fixture(1, resize=2, width=100, horizontal_direction=2)
    resized = run(exe, "center_resize_children", data, folder)
    assert size(resized, 2)["width"] == size(resized, 3)["width"] == 32.5
    close(position(resized, 2)["x"], -23.75, "child resize uses the configured base gap")

    data = fixture(1, horizontal_direction=2)
    data[-1]["_N$spacingModeX"] = 1
    root, component, other = len(data), len(data) + 1, len(data) + 2
    data[0]["data"] = ref(root)
    data[1]["_parent"] = ref(root)
    data.extend([node("PageView", children=(1, other), components=(component,)),
                 {"__type__": "cc.PageView", "node": ref(root), "_N$content": ref(1)},
                 node("Other", parent=root)])
    page_view = run(exe, "page_view_content_keeps_legacy_layout", data, folder)
    close(position(page_view, 2)["x"], -120, "PageView content keeps its fixed layout")
    close(position(page_view, 3)["x"], -80, "PageView ignores average distribution for pages")
    data[component]["__type__"] = "cc.ScrollView"
    scroll_view = run(exe, "scroll_view_content_distributes", data, folder)
    close(position(scroll_view, 2)["x"], -71.25, "ScrollView content can distribute")
    data[component]["__type__"] = "cc.PageView"
    data[component]["_N$content"] = ref(other)
    nested_layout = run(exe, "page_view_child_layout_can_distribute", data, folder)
    close(position(nested_layout, 2)["x"], -71.25, "another layout inside PageView can distribute")
    close(position(nested_layout, 3)["x"], 66.25, "average distribution adds equal space")


def test_dx_cell_margins(exe):
    folder = OUT / "Tools/CocosCreator/project_hd/assets/Fixtures"
    data = fixture(1, children=[("A", 0, 42, 40, 20), ("B", 0, -6, 30, 10)])
    layout = data[4]
    layout["_N$spacingModeX"] = 1
    margin = add_component(data, 2, "cc.LayoutCellMargin", **{
        "_N$marginLeft": 8, "marginLeft": 99, "marginRight": 6, "_N$marginTop": 7,
    })
    result = run(exe, "cell_margin_row", data, folder)
    assert position(result, 2) == {"x": -112, "y": 23, "z": 0}
    assert position(result, 3) == {"x": -66, "y": -6, "z": 0}
    vk = run(exe, "vk_ignores_cell_margin", data)
    assert position(vk, 2) == {"x": -120, "y": 42, "z": 0}

    layout["_N$horizontalDirection"] = 2
    result = run(exe, "cell_margin_keeps_center", data, folder)
    close(position(result, 2)["x"], -21.5, "cell margins disable space around, while CENTER still works")
    layout["_N$horizontalDirection"] = 1
    result = run(exe, "cell_margin_rtl", data, folder)
    close(position(result, 2)["x"], 104, "RTL uses the right margin first")
    close(position(result, 3)["x"], 56, "RTL includes both margins before the second cell")

    layout["_N$horizontalDirection"] = 0
    add_component(data, 2, "cc.Widget", _alignFlags=1, _top=0, _isAbsTop=True)
    result = run(exe, "cell_margin_row_widget", data, folder)
    close(position(result, 2)["y"], 40, "vertical Widget anchor owns the row's cross axis")
    margin["_enabled"] = False
    result = run(exe, "disabled_cell_margin_keeps_space_around", data, folder)
    close(position(result, 2)["x"], -71.25, "an inactive component does not disable space around")

    data = fixture(2, resize=2, width=120, height=200,
                   children=[("A", -70, 0, 40, 20), ("B", 19, 0, 30, 10)])
    add_component(data, 2, "cc.LayoutCellMargin", **{
        "_N$marginTop": 12, "_N$marginBottom": 3, "_N$marginLeft": 6, "_N$marginRight": 1e100,
    })
    result = run(exe, "cell_margin_column_resize_children", data, folder)
    assert size(result, 2)["height"] == size(result, 3)["height"] == 74
    assert position(result, 2) == {"x": -24, "y": 41, "z": 0}
    assert position(result, 3) == {"x": 19, "y": -43, "z": 0}

    data = fixture(3, resize=1, width=110, height=100,
                   children=[("A", 0, 0, 30, 10), ("B", 0, 0, 40, 20), ("C", 0, 0, 50, 30)])
    add_component(data, 2, "cc.LayoutCellMargin", marginLeft=6, marginRight=5, marginTop=3, marginBottom=4)
    result = run(exe, "cell_margin_grid_wrap_resize", data, folder)
    assert size(result, 1) == {"width": 110, "height": 111}
    for index, (x, y) in enumerate([(-24, 37.5), (-25, 11.5), (-20, -20.5)], 2):
        assert position(result, index) == {"x": x, "y": y, "z": 0}

    data = fixture(1, width=200, children=[("A", 0, 90, 30, 10)])
    add_component(data, 2, "cc.LayoutCellMargin", marginTop=5)
    root, follower, target = len(data), len(data) + 1, len(data) + 2
    data[0]["data"] = ref(root)
    data[1]["_parent"] = ref(root)
    data.extend([node("Root", children=(1, follower, target)), node("Follower", parent=root, width=10, height=10),
                 node("SizeTarget", parent=root, width=20, height=40)])
    add_component(data, 1, "cc.Widget", _alignFlags=0, sizeAnchorTarget=ref(target),
                  sizeAnchorHeight=True, sizeAnchorHeightOffset=80)
    add_component(data, 2, "cc.Widget", _alignFlags=0, sizeAnchorTarget=ref(target), sizeAnchorHeight=True)
    add_component(data, follower, "cc.Widget", _alignFlags=4, _target=ref(2), _bottom=0, _isAbsBottom=True)
    result = run(exe, "cell_margin_widget_dependencies", data, folder)
    assert size(result, 1)["height"] == 120 and size(result, 2)["height"] == 40
    close(position(result, 2)["y"], 25, "clamp sees final child and container sizes")
    close(position(result, follower)["y"], 10, "cross-node Widget sees the clamped position")

    data = fixture(1, children=[("A", 0, 42, 40, 20)])
    add_component(data, 2, "cc.LayoutCellMargin", marginLeft=8, marginTop=7)
    root = len(data)
    data[0]["data"] = ref(root)
    data[1]["_parent"] = ref(root)
    data.append(node("PageView", children=(1,)))
    add_component(data, root, "cc.PageView", **{"_N$content": ref(1)})
    result = run(exe, "page_view_content_ignores_cell_margin", data, folder)
    assert position(result, 2) == {"x": -120, "y": 42, "z": 0}


def test_dx_wrap(exe):
    folder = OUT / "Tools/CocosCreator/project_hd/assets/Fixtures"
    data = fixture(4, width=110, horizontal_direction=2, vertical_direction=2,
                   children=[("A", 0, 0, 30, 10), ("B", 0, 0, 40, 20), ("C", 0, 0, 50, 30),
                             ("Inactive", 0, 99, 400, 50)])
    layout = data[-1]
    layout.update(_wrapRowReverse=1, _wrapItemVerticalAlign=1)
    data[5]["_active"] = False
    result = run(exe, "wrap_center_reversed", data, folder)
    for index, (x, y) in enumerate([(-27.5, -13.5), (12.5, -13.5), (-5, 18.5), (0, 99)], 2):
        assert position(result, index) == {"x": x, "y": y, "z": 0}
    layout["_resize"] = 1
    result = run(exe, "wrap_resize_height", data, folder)
    assert size(result, 1) == {"width": 110, "height": 87}
    layout.update(_wrapRowReverse=0, _wrapItemVerticalAlign=0)
    add_component(data, 2, "cc.LayoutCellMargin", marginLeft=5, marginTop=3, marginBottom=2)
    result = run(exe, "wrap_cell_margin", data, folder)
    assert position(result, 2) == {"x": -25, "y": 25.5, "z": 0}
    assert position(result, 4) == {"x": -5, "y": -8.5, "z": 0}
    vk = run(exe, "vk_ignores_wrap", data)
    assert position(vk, 2) == {"x": 0, "y": 0, "z": 0}
    assert size(vk, 1) == {"width": 110, "height": 100}

    data = fixture(4, width=110, resize=1,
                   children=[("Block", 0, 0, 45, 16), ("Label", 0, 0, 20, 20)])
    layout = data[-1]
    add_component(data, 3, "cc.Label", _isSystemFontUsed=True, _fontSize=20, _lineHeight=24,
                  **{"_N$string": "WW\nW", "_N$fontFamily": "Arial", "_N$overflow": 0})
    root, follower = len(data), len(data) + 1
    data[0]["data"] = ref(root)
    data[1]["_parent"] = ref(root)
    data.extend([node("Root", children=(follower, 1)), node("Follower", parent=root)])
    add_component(data, follower, "cc.Widget", sizeAnchorTarget=ref(3),
                  sizeAnchorWidth=True, sizeAnchorHeight=True)
    result = run(exe, "wrap_inline_widget", data, folder)
    # The block leaves room for one W. The second W and the text after the
    # explicit newline each occupy their own row.
    assert size(result, 1) == {"width": 110, "height": 116}
    assert size(result, 3)["height"] == 86
    assert 65 < size(result, 3)["width"] < 74
    assert size(result, follower) == size(result, 3)
    layout["_N$layoutType"] = 1
    result = run(exe, "leave_wrap_restores_label", data, folder)
    assert size(result, 3)["height"] == 48


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "prefab_preview_c++.exe")
    args = parser.parse_args()

    none = run(args.exe, "none", fixture(0))
    close(position(none, 2)["x"], 0, "NONE keeps child A x")
    close(position(none, 3)["x"], 0, "NONE keeps child B x")

    horizontal = run(args.exe, "horizontal", fixture(1))
    close(position(horizontal, 2)["x"], -120, "horizontal child A")
    close(position(horizontal, 3)["x"], -80, "horizontal child B")

    rtl = run(args.exe, "horizontal_rtl", fixture(1, horizontal_direction=1))
    close(position(rtl, 2)["x"], 110, "horizontal RTL child A")
    close(position(rtl, 3)["x"], 70, "horizontal RTL child B")

    vertical = run(args.exe, "vertical", fixture(2, width=120, height=240))
    close(position(vertical, 2)["y"], 100, "vertical child A")
    close(position(vertical, 3)["y"], 78, "vertical child B")

    grid = run(args.exe, "grid", fixture(3, width=110, height=100,
                                         children=[("A", 0, 0, 30, 10),
                                                   ("B", 0, 0, 40, 10),
                                                   ("C", 0, 0, 50, 10)]))
    close(position(grid, 2)["x"], -30, "grid first item")
    close(position(grid, 3)["x"], 10, "grid second item")
    close(position(grid, 4)["x"], -20, "grid wrapped item")
    close(position(grid, 4)["y"], 18, "grid wrapped row")

    grid_children = run(args.exe, "grid_children", fixture(3, resize=2, width=100, height=100,
                                                            children=[("A", 0, 0, 30, 10),
                                                                      ("B", 0, 0, 40, 10)],
                                                            cell=(25, 15)))
    assert size(grid_children, 2)["width"] == 25 and size(grid_children, 2)["height"] == 15
    assert size(grid_children, 3)["width"] == 25 and size(grid_children, 3)["height"] == 15

    container = run(args.exe, "horizontal_container", fixture(1, resize=1, width=1, height=100))
    close(size(container, 1)["width"], 105, "container resize width")

    # Real Creator component templates always contain this serialized cache.
    grid_container_data = fixture(3, resize=1, width=110, height=100,
                                  children=[("A", 0, 0, 30, 10), ("B", 0, 0, 40, 10),
                                            ("C", 0, 0, 50, 10)])
    grid_container_data[-1]["_layoutSize"] = {"__type__": "cc.Size", "width": 110, "height": 100}
    grid_container = run(args.exe, "grid_container_cached_size", grid_container_data)
    close(size(grid_container, 1)["height"], 57, "GRID CONTAINER recomputes cached height")
    close(position(grid_container, 4)["y"], -3.5, "GRID uses resized container bounds")

    # Vertical start axis fills a column before moving horizontally, in both directions.
    for rtl in (0, 1):
        for down in (0, 1):
            data = fixture(3, resize=1, start_axis=1, width=300, height=100,
                           horizontal_direction=rtl, vertical_direction=down,
                           children=[("A", 0, 0, 20, 30), ("B", 0, 0, 20, 30), ("C", 0, 0, 20, 30)])
            data[-1]["_layoutSize"] = {"__type__": "cc.Size", "width": 300, "height": 100}
            result = run(args.exe, f"grid_vertical_{rtl}_{down}", data)
            close(size(result, 1)["width"], 75, "vertical GRID CONTAINER width")
            close(size(result, 1)["height"], 100, "vertical GRID retains base height")
            close(position(result, 2)["x"], 7.5 if rtl else -17.5, "first grid column")
            close(position(result, 4)["x"], -17.5 if rtl else 7.5, "second grid column")
            close(position(result, 2)["y"], 25 if down else -15, "first grid item")
            close(position(result, 3)["y"], -12 if down else 22, "second grid item")
            close(position(result, 4)["y"], 25 if down else -15, "column wraps to start")

    # Hidden orthogonal settings and Cell Size must not affect one-axis layouts.
    for kind, hidden in ((1, ('paddingTop', 'paddingBottom', 'spacingY', 'startAxis', 'verticalDirection')),
                         (2, ('paddingLeft', 'paddingRight', 'spacingX', 'startAxis', 'horizontalDirection'))):
        for resize in range(3):
            original = fixture(kind, resize=resize)
            baseline = run(args.exe, f"axis_{kind}_{resize}", original)
            for key in hidden:
                original[-1]['_N$' + key] = 1 if key.endswith(('Axis', 'Direction')) else 999
            original[-1]['_N$cellSize'] = {'__type__': 'cc.Size', 'width': 888, 'height': 777}
            changed = run(args.exe, f"axis_{kind}_{resize}_hidden", original)
            for index in (1, 2, 3):
                assert position(baseline, index) == position(changed, index)
                assert size(baseline, index) == size(changed, index)
            if resize == 2:
                dimension = 'width' if kind == 1 else 'height'
                expected = 132.5 if kind == 1 else 31.5
                for index in (2, 3):
                    close(size(changed, index)[dimension], expected, "CHILDREN divides available axis")

    for resize in range(3):
        data = fixture(0, resize=resize, children=[("A", -30, 5, 40, 20), ("B", 40, 25, 30, 10)])
        result = run(args.exe, f"none_resize_{resize}", data)
        for index, x, y in ((2, -30, 5), (3, 40, 25)):
            close(position(result, index)['x'], x, "NONE retains x")
            close(position(result, index)['y'], y, "NONE retains y")
        assert size(result, 2) == {'width': 40, 'height': 20}
        if resize == 1:
            assert size(result, 1) == {'width': 135, 'height': 65}
        else:
            assert size(result, 1) == {'width': 300, 'height': 100}

    for affected in (False, True):
        data = fixture(1, resize=1)
        data[2]['_trs']['array'][7] = -2
        data[-1]['_N$affectedByScale'] = affected
        result = run(args.exe, f"scaled_{affected}", data)
        close(size(result, 1)['width'], 145 if affected else 105, "Affected By Scale uses absolute scale")

    data = fixture(1, resize=1)
    data[3]['_active'] = False
    result = run(args.exe, 'inactive_child', data)
    close(size(result, 1)['width'], 70, "inactive child excluded from CONTAINER")
    data[-1]['_enabled'] = False
    result = run(args.exe, 'disabled_layout', data)
    assert size(result, 1) == {'width': 300, 'height': 100}
    close(position(result, 2)['x'], 0, "disabled Layout retains child position")

    for absolute in (False, True):
        data = fixture(1)
        data[2]['_components'] = [ref(len(data))]
        data.append({'__type__': 'cc.Widget', 'node': ref(2), '_enabled': True,
                     '_alignFlags': 8, '_left': 0, '_isAbsLeft': absolute, 'alignMode': 1})
        result = run(args.exe, f'layout_widget_{absolute}', data)
        close(position(result, 2)['x'], -120, "Layout position survives Widget recalculation")
        widget = next(c for c in result['2']['components'] if c['type'] == 'cc.Widget')
        close(widget['left'], 10 if absolute else 10 / 300, "Layout writes Widget margin in its original unit")
    test_dx_arrangement(args.exe)
    test_dx_cell_margins(args.exe)
    test_dx_wrap(args.exe)
    print("PASS cc.Layout resize matrix, DX arrangement, cell margins, and Wrap")


if __name__ == "__main__":
    main()
