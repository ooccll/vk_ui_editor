"""Build and run the Windows in-process Lua cache regression. Run: python tests/lua_cache.py"""
from collections import Counter
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[1]


def main():
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        exe = work / "lua_cache_test.exe"
        subprocess.run([
            "zig", "c++", "-target", "x86_64-windows-gnu", "-mcpu=baseline", "-std=c++17",
            "-O0", "-I.", "-Isrc", "tests/lua_cache_test.cpp",
            "src/lua_analyzer.cpp", "src/lua_file_cache.cpp", "src/prefab_id_resolver.cpp",
            "src/font_tables.cpp", "src/util.cpp", "-o", str(exe),
        ], cwd=ROOT, check=True, timeout=180)
        source_a = work / "project-a/Shared.lua"
        source_b = work / "project-b/Shared.lua"
        source_a.parent.mkdir()
        source_b.parent.mkdir()
        source_a.write_text("function View:Show(prefab)\n"
                            "    UIHelper.AddPrefab(prefab, self.container)\nend\n", encoding="utf-8")
        source_b.write_text("UIHelper.AddPrefab(PREFAB_ID.WidgetOther, self.container)\n", encoding="utf-8")
        tables = []
        for project, prefab_id in ((source_a.parent, 10), (source_b.parent, 20)):
            ids = project / "Lua/Def/PREFAB_ID.lua"
            tab = project / "Lua/Tab/UIPrefabTab.lua"
            ids.parent.mkdir(parents=True)
            tab.parent.mkdir(parents=True)
            contents = f"Shared = {prefab_id}\n"
            if project == source_a.parent:
                contents += "UIHelper.AddPrefab(PREFAB_ID.WidgetFromIdFile, self.container)\n"
            ids.write_text(contents, encoding="utf-8")
            tables.extend([ids, tab])
        (source_b.parent / "Lua/Tab/UIPrefabTab.lua").write_text(
            '[20] = {["szFilePath"] = "B.prefab.ccreator", ["szPrefabName"] = "Shared"}', encoding="utf-8")
        result = subprocess.run([str(exe)], cwd=work, env={**os.environ, "PREFAB_PROFILE": "1"},
                                capture_output=True, encoding="utf-8", timeout=30)
        assert result.returncode == 0, result.stderr

        counts = Counter()
        for line in result.stderr.splitlines():
            if line.startswith("[lua-cache] "):
                _, event, path = line.split(" ", 2)
                counts[(os.path.normcase(os.path.normpath(path)), event)] += 1
        expected = Counter()
        for source, contexts in ((source_a, 3), (source_b, 1), (work / "retry.lua", 1)):
            key = os.path.normcase(str(source))
            for event, count in (("read", 1), ("parse", 1), ("analyze", contexts)):
                expected[(key, event)] = count
        for table in tables:
            key = os.path.normcase(str(table))
            expected[(key, "read")] = expected[(key, "map-parse")] = 1
        ids_as_script = os.path.normcase(str(source_a.parent / "Lua/Def/PREFAB_ID.lua"))
        expected[(ids_as_script, "parse")] = expected[(ids_as_script, "analyze")] = 1
        assert counts == expected, f"Unexpected events {counts - expected}; missing events {expected - counts}"
        print("PASS concurrent Lua reads, path aliases, context reuse, project isolation and retry")


if __name__ == "__main__":
    main()
