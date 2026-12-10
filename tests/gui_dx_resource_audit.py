"""Run the DX resource audit from ImGui against a disposable DX checkout."""
import argparse
import base64
import gzip
import json
import os
from pathlib import Path
import re
import shutil
from tempfile import TemporaryDirectory

import gui_inspector_edit as ui
from gui_add_component import fixture
from gui_dx_button import act
from gui_list_view import hover_click


def snapshot(report):
    html = report.read_text(encoding="utf-8")
    match = re.search(r'<script id="snapshot"[^>]*>([^<]+)</script>', html)
    assert match and 'id="regenerate" hidden' in html
    return json.loads(gzip.decompress(base64.b64decode(match[1])))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--creator-project", type=Path, required=True)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="dx-resource-audit-") as temp:
        root = Path(temp)
        ui.OUT = root
        ui.PROJECT = root / "Tools/CocosCreator/project_hd"
        ui.PREFABS = ui.PROJECT / "assets/Fixtures"
        ui.PREFABS.mkdir(parents=True)
        (ui.PROJECT / "project.json").write_text('{"version":"2.4.9","ui_solution":"hd"}', encoding="utf-8")
        scanner = ui.PROJECT / "Tools/UIResourceAudit"
        scanner.mkdir(parents=True)
        for name in ("audit.py", "evidence.py", "inventory.py", "refresh_helper.py", "snapshot.py", "report.template.html"):
            shutil.copyfile(args.creator_project / "Tools/UIResourceAudit" / name, scanner / name)

        product = root / "JX3Native/ui"
        texture, atlas = product / "Texture/alpha", product / "UIAtlas/beta"
        for path in (texture, atlas, product / "Lua", root / "comparison"):
            path.mkdir(parents=True)
        (texture / "original.png").write_bytes(b"same png fixture")
        (atlas / "duplicate.png").write_bytes(b"same png fixture")
        (product / "Lua/fixture.lua").write_text('local resource = "Texture/alpha/original.png"\n', encoding="utf-8")
        os.environ["JX3_DX_UI"] = str(root / "comparison")
        os.environ["LOCALAPPDATA"] = str(root / "app-data")
        os.environ["PREFAB_TEST_DISABLE_SFX_WARMUP"] = "1"

        actions = hover_click(4, "menu-tools") + hover_click(10, "dx-ui-resource-audit")
        actions += hover_click(17, "dx-audit-start") + [act(24, "wait", ms=1800)]

        def audit(name, *, title_close=False):
            script = actions
            if title_close:
                script = actions + [act(29, "layout-checkpoint")] + hover_click(32, "dx-audit-title-close")
            report, before, after = ui.run(args.exe.resolve(), name, script, frames=38, data=fixture())
            state = report["dxResourceAudit"]
            assert state["status"] == "报告已生成" and not state["running"], state
            assert before == after and not report["dirty"]
            controls = report["controls"]
            if title_close:
                assert "dx-audit-open" not in controls, controls
                controls = next(event["controls"] for event in report["events"] if event["op"] == "layout-checkpoint")
            start, opened, close, title = [controls[key] for key in
                ("dx-audit-start", "dx-audit-open", "dx-audit-close", "dx-audit-title-close")]
            assert start[2] < opened[0] and opened[2] < close[0] and abs(close[2] - title[2]) < 24, controls
            path = Path(state["report"])
            assert path.is_relative_to(root / "app-data/PrefabPreview/resource-audit")
            assert not (scanner / path.name).exists()
            return snapshot(path)

        first = audit("dx_audit_first_scan", title_close=True)
        assert len(first["F"]) == 2 and len(first["G"]) == 1 and first["S"]["compare"] is None
        assert any("fixture.lua" in path for path in first["P"]), first["P"]
        (texture / "new.bin").write_bytes(b"added resource")
        second = audit("dx_audit_second_scan")
        assert len(second["F"]) == 3 and second["S"]["compare"]["count"] == 1
        assert second["S"]["compare"]["growth"][0] == ["Texture/alpha", len(b"added resource"), 1]

        (scanner / "report.template.html").write_text("<p>Invalid template</p>", encoding="utf-8")
        failed, before, after = ui.run(args.exe.resolve(), "dx_audit_failure_keeps_report", actions,
                                       frames=35, data=fixture())
        state = failed["dxResourceAudit"]
        assert not state["running"] and "报告模板的占位符不完整" in state["status"], state
        assert before == after and snapshot(Path(state["report"])) == second


if __name__ == "__main__":
    main()
