"""prefab_id_parity.py — C++ resolve 子命令 vs Python prefab_id_resolver.py 对拍。

比较三件事：
  1. name → id 映射（全量）
  2. id → (szFilePath, szPrefabName) 映射（全量）
  3. 每个 name 的 resolve_prefab_name 结果（路径，按 normpath 比较）

用法：
  python tests/prefab_id_parity.py --exe prefab_preview_c++.exe ^
      --client-mui G:/HD/sword3-products/client/mui ^
      --prefab-root G:/HD/.../assets/Prefab
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PY_TOOL = os.path.abspath(os.path.join(HERE, "..", "..", "prefab_preview"))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=os.path.join(HERE, "..", "prefab_preview_c++.exe"))
    ap.add_argument("--py-tool", default=DEFAULT_PY_TOOL)
    ap.add_argument("--client-mui", required=True)
    ap.add_argument("--prefab-root", required=True)
    ap.add_argument("--export", default=None, help="另存 C++ --all 输出（便于取证）")
    args = ap.parse_args()

    exe = os.path.abspath(args.exe)
    if not os.path.isfile(exe):
        print(f"找不到可执行文件: {exe}", file=sys.stderr)
        return 2

    sys.path.insert(0, os.path.abspath(args.py_tool))
    import prefab_id_resolver  # type: ignore

    prefab_id_resolver.load(args.client_mui)
    py_names = dict(prefab_id_resolver._name_to_id)
    py_infos = {int(k): dict(v) for k, v in prefab_id_resolver._id_to_info.items()}

    proc = subprocess.run(
        [exe, "resolve", "--client-mui", args.client_mui, "--prefab-root", args.prefab_root, "--all"],
        capture_output=True, text=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        print(f"C++ resolve 失败 rc={proc.returncode}: {proc.stderr.strip()}", file=sys.stderr)
        return 1
    cpp = json.loads(proc.stdout)
    if args.export:
        with open(args.export, "w", encoding="utf-8") as f:
            json.dump(cpp, f, ensure_ascii=False, indent=2)

    failures = []

    cpp_names = {e["name"]: e["id"] for e in cpp["names"]}
    if len(py_names) != len(cpp_names):
        failures.append(f"name 映射数量不一致 py={len(py_names)} cpp={len(cpp_names)}")
    missing = sorted(set(py_names) - set(cpp_names))[:10]
    extra = sorted(set(cpp_names) - set(py_names))[:10]
    if missing:
        failures.append(f"C++ 缺 name: {missing}")
    if extra:
        failures.append(f"C++ 多 name: {extra}")
    diff_names = [n for n in set(py_names) & set(cpp_names) if py_names[n] != cpp_names[n]]
    if diff_names:
        failures.append(f"name→id 不一致 {len(diff_names)} 项，例如 "
                        + "; ".join(f"{n}: py={py_names[n]} cpp={cpp_names[n]}" for n in diff_names[:5]))

    cpp_infos = {e["id"]: {"szFilePath": e["szFilePath"], "szPrefabName": e["szPrefabName"]}
                 for e in cpp["infos"]}
    if len(py_infos) != len(cpp_infos):
        failures.append(f"id 映射数量不一致 py={len(py_infos)} cpp={len(cpp_infos)}")
    missing = sorted(set(py_infos) - set(cpp_infos))[:10]
    extra = sorted(set(cpp_infos) - set(py_infos))[:10]
    if missing:
        failures.append(f"C++ 缺 id: {missing}")
    if extra:
        failures.append(f"C++ 多 id: {extra}")
    diff_ids = [i for i in set(py_infos) & set(cpp_infos) if py_infos[i] != cpp_infos[i]]
    if diff_ids:
        failures.append(f"id→info 不一致 {len(diff_ids)} 项，例如 "
                        + "; ".join(f"{i}: py={py_infos[i]} cpp={cpp_infos[i]}" for i in diff_ids[:5]))

    # resolve 路径比较（按 normpath）
    resolved_diff = []
    fallback_hits = 0
    for e in cpp["names"]:
        name = e["name"]
        py_path = prefab_id_resolver.resolve_prefab_name(name, args.prefab_root)
        cpp_path = e.get("path")
        py_norm = os.path.normcase(os.path.normpath(py_path)) if py_path else None
        cpp_norm = os.path.normcase(os.path.normpath(cpp_path)) if cpp_path else None
        if py_norm != cpp_norm:
            resolved_diff.append(f"{name}: py={py_path} cpp={cpp_path}")
        # 回退（basename 递归查找）触发判定：记录的相对路径不存在
        info = py_infos.get(py_names.get(name))
        if info:
            direct = os.path.join(args.prefab_root, info["szFilePath"].replace(".ccreator", "").replace("/", os.sep))
            if py_path and not os.path.exists(direct):
                fallback_hits += 1
    if resolved_diff:
        failures.append(f"resolve 路径不一致 {len(resolved_diff)} 项，例如 " + "; ".join(resolved_diff[:5]))

    print(f"name 映射 {len(cpp_names)} 条；id 映射 {len(cpp_infos)} 条；"
          f"resolve 覆盖 {len(cpp['names'])} 条；basename 回退命中 {fallback_hits} 条")

    if failures:
        print(f"\n===== prefab_id 对拍失败 {len(failures)} 项 =====")
        for line in failures:
            print(line)
        return 1
    print("\n[OK] prefab_id_resolver 对拍一致（name→id / id→info / resolve 路径）")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())