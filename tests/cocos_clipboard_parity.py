"""cocos_clipboard_parity.py — Cocos 剪贴板桥 Python↔C++ 对拍（阶段 2，cocos_clipboard）。

覆盖：
  1) `--payload`：`build_node_subtree_payload` 的对象列表逐字段（多 prefab、多节点）；
  2) `--bridge`：桥接 payload 文件（忽略 createdAt）与路径；
  3) `--encode-sample`：`_replace_sample_json` / `_encode_like_sample` 的文本与字节
     （合成样本：数组/容器键/单 cc.Node、CF_UNICODETEXT、UTF-16 前缀、尾随 NUL）；
  4) `--formats`：与 Python `describe_clipboard_formats()` 在同一剪贴板状态下的逐行比较；
  5) `--copy`：仅当当前剪贴板**无** Cocos 样本时比较“无样本”报错（有样本时不运行，
     以免覆盖用户剪贴板）。

用法：
  python tests/cocos_clipboard_parity.py --exe prefab_preview_c++.exe ^
      --prefab-root G:/HD/.../assets/Prefab [--limit 10] [--only rel.prefab]...
"""
from __future__ import annotations

import argparse
import base64
import contextlib
import io
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PY_TOOL = os.path.abspath(os.path.join(HERE, "..", "..", "prefab_preview"))


def run(exe, args):
    proc = subprocess.run([exe] + args, capture_output=True, text=True,
                          encoding="utf-8", errors="replace")
    return proc


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=os.path.join(HERE, "..", "prefab_preview_c++.exe"))
    ap.add_argument("--py-tool", default=DEFAULT_PY_TOOL)
    ap.add_argument("--prefab-root", required=True)
    ap.add_argument("--index", default=None)
    ap.add_argument("--limit", type=int, default=10)
    ap.add_argument("--only", nargs="*", default=None)
    args = ap.parse_args()

    exe = os.path.abspath(args.exe)
    prefab_root = os.path.abspath(args.prefab_root)
    py_tool = os.path.abspath(args.py_tool)
    sys.path.insert(0, py_tool)

    bridge_dir = tempfile.mkdtemp(prefix="cb_bridge_")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = bridge_dir

    import cocos_clipboard as cc  # type: ignore

    failures = []
    payload_checks = 0
    encode_checks = 0

    # ---------- 4) formats（同一剪贴板状态的逐行比较） ----------
    py_lines = cc.describe_clipboard_formats(cc.sample_cocos_clipboard())
    proc = run(exe, ["clipboard", "--formats"])
    if proc.returncode != 0:
        failures.append(f"[formats] C++ rc={proc.returncode}: {proc.stderr.strip()}")
    else:
        cpp_lines = json.loads(proc.stdout)["lines"]
        if py_lines != cpp_lines:
            failures.append(f"[formats] 行不一致\n  py ={py_lines}\n  cpp={cpp_lines}")

    # ---------- 5) copy 无样本报错（有样本时跳过，避免覆盖剪贴板） ----------
    if not cc.has_cocos_sample():
        sample_prefab = os.path.join(prefab_root, "Bag", "PanelBag.prefab")
        if os.path.isfile(sample_prefab):
            try:
                cc.copy_node_subtree_to_cocos(sample_prefab, "1")
                py_err = None
            except Exception as exc:  # noqa: BLE001
                py_err = str(exc)
            proc = run(exe, ["clipboard", "--copy", sample_prefab, "--node", "1"])
            cpp = json.loads(proc.stdout)
            if py_err is not None and (cpp.get("ok") or cpp.get("error") != py_err):
                failures.append(f"[copy] 无样本报错不一致\n  py ={py_err!r}\n  cpp={cpp.get('error')!r}")

    # ---------- 3) encode-sample（合成样本） ----------
    cc_node = {"__type__": "cc.Node", "_name": "A", "_children": []}
    objects = [dict(cc_node), {"__type__": "cc.PrefabInfo", "node": {"__id__": 0}}]
    for label, sample in _synthetic_samples(cc_node):
        py_payload = cc._replace_sample_json(sample, objects)
        py_bytes = cc._encode_like_sample(sample, py_payload)
        sdoc = {
            "fmt": sample.fmt,
            "name": sample.name,
            "text": sample.text,
            "jsonContainerKey": sample.json_container_key,
            "dataBase64": base64.b64encode(sample.data).decode("ascii"),
        }
        with tempfile.TemporaryDirectory(prefix="cb_es_") as td:
            sp = os.path.join(td, "sample.json")
            op = os.path.join(td, "objects.json")
            with open(sp, "w", encoding="utf-8") as f:
                json.dump(sdoc, f, ensure_ascii=False)
            with open(op, "w", encoding="utf-8") as f:
                json.dump(objects, f, ensure_ascii=False)
            proc = run(exe, ["clipboard", "--encode-sample", "--sample", sp, "--objects", op])
        if proc.returncode != 0:
            failures.append(f"[encode] {label} C++ rc={proc.returncode}: {proc.stderr.strip()}")
            continue
        cpp = json.loads(proc.stdout)
        encode_checks += 1
        if cpp.get("text") != py_payload:
            failures.append(f"[encode] {label} text 不一致\n  py ={py_payload!r}\n  cpp={cpp.get('text')!r}")
        if base64.b64decode(cpp.get("bytesBase64") or "") != py_bytes:
            failures.append(f"[encode] {label} bytes 不一致")

    # ---------- 1) payload / 2) bridge ----------
    if args.only:
        rels = list(args.only)
    else:
        with open(args.index or os.path.join(py_tool, "prefab_search_index.json"), "r",
                  encoding="utf-8") as f:
            index = json.load(f)
        rels = sorted(it["rel_path"] for it in index.get("items", []))
        if args.limit > 0 and args.limit < len(rels):
            step = max(1, len(rels) // args.limit)
            rels = rels[::step][: args.limit]

    for rel in rels:
        abs_path = os.path.join(prefab_root, rel.replace("/", os.sep))
        if not os.path.isfile(abs_path):
            continue
        with open(abs_path, "r", encoding="utf-8") as f:
            data = json.load(f)
        node_ids = [i for i, obj in enumerate(data)
                    if isinstance(obj, dict) and obj.get("__type__") == "cc.Node"]
        if not node_ids:
            continue
        # 根节点 + 首尾若干节点
        picks = sorted(set([node_ids[0], node_ids[-1]] + node_ids[1:3]))
        for node_id in picks:
            node_str = str(node_id)
            try:
                py_objects = cc.build_node_subtree_payload(abs_path, node_str)
            except Exception as exc:  # noqa: BLE001
                failures.append(f"[payload] {rel} node {node_str} Python 异常: {exc}")
                continue
            proc = run(exe, ["clipboard", "--payload", abs_path, "--node", node_str])
            if proc.returncode != 0:
                failures.append(f"[payload] {rel} node {node_str} C++ rc={proc.returncode}: {proc.stderr.strip()}")
                continue
            cpp = json.loads(proc.stdout)
            payload_checks += 1
            if py_objects != cpp.get("objects"):
                failures.append(f"[payload] {rel} node {node_str} 对象不一致\n"
                                f"  首个差异: {first_diff(py_objects, cpp.get('objects'))}")

        # bridge：取根节点
        root = str(node_ids[0])
        py_path = cc.write_node_subtree_bridge_payload(abs_path, root, "RootName")
        proc = run(exe, ["clipboard", "--bridge", abs_path, "--node", root, "--name", "RootName"])
        if proc.returncode != 0:
            failures.append(f"[bridge] {rel} C++ rc={proc.returncode}: {proc.stderr.strip()}")
            continue
        cpp_path = json.loads(proc.stdout)["payload_path"]
        py_doc = json.load(open(py_path, encoding="utf-8"))
        cpp_doc = json.load(open(cpp_path, encoding="utf-8"))
        py_doc.pop("createdAt", None)
        cpp_doc.pop("createdAt", None)
        for doc in (py_doc, cpp_doc):
            doc["prefabPath"] = os.path.normcase(os.path.normpath(doc["prefabPath"]))
        if py_doc != cpp_doc:
            failures.append(f"[bridge] {rel} payload 不一致\n  首个差异: {first_diff(py_doc, cpp_doc)}")

    print(f"[clipboard] payload 校验 {payload_checks} 项、encode-sample {encode_checks} 项，"
          f"累计失败 {len(failures)}")
    if failures:
        print(f"\n===== 剪贴板桥对拍失败 {len(failures)} 项 =====")
        for line in failures[:15]:
            print(line)
        return 1
    print("\n[OK] 剪贴板桥对拍一致")
    return 0


def _synthetic_samples(cc_node):
    """构造与参考实现同形的 ClipboardFormat 样本（不同 JSON 形状与编码）。"""
    import cocos_clipboard as cc  # type: ignore
    arr_text = json.dumps([cc_node], ensure_ascii=False, separators=(",", ":"))
    dict_text = json.dumps({"nodes": [cc_node], "other": 1}, ensure_ascii=False, separators=(",", ":"))
    node_text = json.dumps(cc_node, ensure_ascii=False, separators=(",", ":"))
    samples = [
        ("array-ansi", cc.ClipboardFormat(fmt=1, name="CF_TEXT", data=arr_text.encode("utf-8"),
                                          text=arr_text)),
        ("dict-key", cc.ClipboardFormat(fmt=49161, name="CocosJson", data=dict_text.encode("utf-8"),
                                        text=dict_text, json_container_key="nodes")),
        ("single-node", cc.ClipboardFormat(fmt=1, name="CF_TEXT",
                                           data=(node_text + "\x00").encode("utf-8"),
                                           text=node_text)),
        ("unicode-text", cc.ClipboardFormat(fmt=13, name="CF_UNICODETEXT",
                                            data=(arr_text + "\x00").encode("utf-16-le"),
                                            text=arr_text)),
        ("utf16-prefix", cc.ClipboardFormat(fmt=49162, name="CocosUtf16",
                                            data=b"\xff\xfe" + (arr_text + "\x00").encode("utf-16-le"),
                                            text=arr_text)),
    ]
    return samples


def first_diff(a, b, path="root"):
    if isinstance(a, dict) and isinstance(b, dict):
        for k in sorted(set(a) | set(b)):
            if k not in a:
                return f"{path}.{k}: 仅 cpp ={b[k]!r}"
            if k not in b:
                return f"{path}.{k}: 仅 py ={a[k]!r}"
            if a[k] != b[k]:
                return first_diff(a[k], b[k], f"{path}.{k}")
        return None
    if isinstance(a, list) and isinstance(b, list):
        if len(a) != len(b):
            return f"{path}: 长度 py={len(a)} cpp={len(b)}"
        for i, (x, y) in enumerate(zip(a, b)):
            if x != y:
                return first_diff(x, y, f"{path}[{i}]")
        return None
    return f"{path}: py={a!r} cpp={b!r}"


if __name__ == "__main__":
    raise SystemExit(main())