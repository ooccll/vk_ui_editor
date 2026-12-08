"""Exercise DX atlas output and TortoiseSVN target lists using an isolated repository."""
import argparse
import json
import os
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory

from PIL import Image
import gui_workspace_tabs as tabs
from gui_svn import fixture
from gui_atlas_tools import junction
from svn_commit_test import command, write, SVN, ADMIN


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--creator-project", type=Path, default=Path(os.environ.get(
        "PREFAB_PREVIEW_CCREATOR_TEST_DX_PROJECT", "M:/jx3ue/JX3Client/Tools/CocosCreator/project_hd")))
    source = parser.parse_args().creator_project
    exe = tabs.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe"
    with TemporaryDirectory(prefix="dx-project-tools-") as tmp:
        tmp = Path(tmp)
        tabs.OUT = tmp / "reports"
        repo, wc = tmp / "repo", tmp / "JX3Client"
        command(ADMIN, "create", repo)
        command(SVN, "checkout", repo.as_uri(), wc)
        project = wc / "Tools/CocosCreator/project_hd"
        engine = project.parent / "engine"
        product = wc / "JX3Native/ui"
        product_atlas = product / "UIAtlas"
        prefabs = project / "assets/Prefab"
        for directory in (prefabs, project / "UIAtlas", engine / "cocos2d", engine / "editor",
                          product_atlas, product / "Lua/Tab", product / "Resource"):
            directory.mkdir(parents=True)
        write(engine / "modules.json", {})
        write(project / "project.json", {"version": "2.4.9", "ui_solution": "hd"})
        write(project / "settings/creator-luacpp-support.json", {"autoBuild": True, "path": "../../../JX3Native/ui"})
        write(project / "settings/project.json", {"collision-matrix": [[True]]})
        tools = project / "Tools/SpriteNameToFile"
        tools.mkdir(parents=True)
        for name in ("SpriteNameToFile.ini", "SpriteNameToFile.exe"):
            shutil.copy2(source / "Tools/SpriteNameToFile" / name, tools / name)
        shutil.copytree(source / "packages", project / "packages")
        prefab = write(prefabs / "One.prefab", fixture("One"))
        other = write(prefabs / "Two.prefab", fixture("Two"))
        png = product_atlas / "Panel.png"
        Image.new("RGBA", (8, 8), "red").save(png)
        meta = write(png.with_suffix(".plist.meta"), {"uuid":"fixture-atlas", "subMetas": {
            "frame.png": {"width":8, "height":8, "rawWidth":8, "rawHeight":8, "trimX":0, "trimY":0,
                          "rotated":False, "texture_path":"UIAtlas/Panel.png", "offsetX":0, "offsetY":0}}})
        baseline_meta = meta.read_bytes()
        output = png.with_suffix(".json")
        mapping = product / "Lua/Tab/UISpriteNameToFileTab.lua"
        command(SVN, "add", prefabs, project / "settings", product, engine, "--parents")
        command(SVN, "commit", wc, "-m", "isolated baseline")
        junction(project / "assets/UIAtlas", product_atlas)

        def run(case, actions, frames=46):
            return tabs.run(exe, case, [{"frame": 1, "op": "svn-no-launch"}] + actions,
                            root=prefabs, source=prefab, reset=False, frames=frames)

        def menu(top, item):
            return tabs.click(7, top) + tabs.click(14, item)

        full = run("dx_refresh", menu("menu-atlas", "menu-atlas-refresh") +
                   tabs.click(23, "atlas-refresh-action") + [{"frame":30, "op":"atlas-wait"}])
        assert full["atlas"]["result"]["ok"], full["atlas"]
        assert json.loads(output.read_bytes())[0]["name"] == "frame.png"
        assert "frame.png" in mapping.read_text("utf-8") and meta.read_bytes() == baseline_meta
        write(output, [{"name": "index-only.png"}])
        snap = output.read_bytes()
        mapped = run("dx_mapping_only", menu("menu-atlas", "menu-atlas-index") +
                     tabs.click(23, "atlas-refresh-action") + [{"frame":30, "op":"atlas-wait"}])
        assert mapped["atlas"]["result"]["ok"] and output.read_bytes() == snap
        assert "index-only.png" in mapping.read_text("utf-8")
        host = run("dx_index_command", [
            {"frame": 2, "op": "ai-prompt", "text": "生成当前 DX 工程的图集映射表"},
            {"frame": 3, "op": "ai-test-begin"},
            {"frame": 5, "op": "ai-test-call", "tool": "prefab_execute_command", "recordAs": "refresh",
             "args": {"command": "atlas.refresh", "parameters": {"indexOnly": True}}},
            {"frame": 7, "op": "ai-test-call", "tool": "prefab_wait_job", "jobFrom": "refresh",
             "waitForJob": True, "timeoutMs": 30000, "args": {}},
            {"frame": 11, "op": "ai-test-end"}])
        finished = [event["result"] for event in host["events"] if event["op"] == "ai-test-call"][-1]
        assert finished["ok"] and finished["result"]["index_status"] == "succeeded" and output.read_bytes() == snap
        previous = mapping.read_bytes()
        broken = write(product_atlas / "Broken.json", "{invalid")
        failed = run("dx_mapping_rollback", menu("menu-atlas", "menu-atlas-index") +
                     tabs.click(23, "atlas-refresh-action") + [{"frame":30, "op":"atlas-wait"}])
        assert not failed["atlas"]["result"]["ok"] and mapping.read_bytes() == previous
        broken.unlink()
        atlas_dir = run("dx_atlas_directory", menu("menu-atlas", "menu-atlas-open-directory"))
        assert Path(atlas_dir["atlas"]["lastExplorerPath"]) == project / "UIAtlas"

        for key, paths in [("update", [project, engine, product]), ("update-all", [wc]),
                           ("commit", [project / "assets", project / "UIAtlas", project / "packages", project / "Tools",
                                       engine / "cocos2d", engine / "editor", engine / "modules.json", product])]:
            report = run("dx_svn_" + key, menu("menu-svn", "menu-svn-" + key))
            field = "commitPaths" if key == "commit" else "updatePaths"
            assert list(map(Path, report["svn"][field])) == paths, report["svn"]
        submit = menu("menu-svn", "menu-svn-current") + [{"frame":22, "op":"wait-svn"}]
        report = run("dx_prefab_commit", [{"frame":4, "op":"set", "id":1, "path":"/_name", "value":"Changed"}] + submit)
        assert report["svn"]["ok"] and report["svn"]["groupCount"] == 1, (report["svn"], report["log"])
        assert (product / "Prefab/One.prefab.ccreator").read_bytes()[4:8] == b"CCRE"
        all_pages = [{"frame":5, "op":"new-tab", "path":str(other)}] + tabs.click(18, "menu-svn")
        all_pages += tabs.click(24, "menu-svn-all") + [{"frame":32, "op":"wait-svn"}]
        report = run("dx_all_prefabs_commit", all_pages, frames=54)
        assert report["svn"]["ok"] and report["svn"]["prefabCount"] == 2, (report["svn"], report["log"])
        assert (product / "Prefab/Two.prefab.ccreator").read_bytes()[4:8] == b"CCRE"


if __name__ == "__main__":
    main()
