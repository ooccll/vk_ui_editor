"""sig_parity.py — C++ sig 子命令 vs Python slice_exporter._rgba_signature 对拍。

覆盖 SHA-1 分组填充边界（消息长度 54/55/56/57/63/64/65/118/119/120/121/127/128/129）
与前缀（"{w}x{h}|"）位数组合。

用法：
  python tests/sig_parity.py --exe prefab_preview_c++.exe
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import random
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=os.path.join(HERE, "..", "prefab_preview_c++.exe"))
    args = ap.parse_args()
    exe = os.path.abspath(args.exe)
    if not os.path.isfile(exe):
        print(f"找不到可执行文件: {exe}", file=sys.stderr)
        return 2

    random.seed(11)
    tmpdir = tempfile.mkdtemp(prefix="sig_parity_")
    checked = 0
    bad = []
    for w in [1, 12, 123, 1234, 12345]:
        for h in [1, 123]:
            prefix = f"{w}x{h}|".encode("ascii")
            for total in [54, 55, 56, 57, 63, 64, 65, 118, 119, 120, 121, 127, 128, 129, 300]:
                datalen = total - len(prefix)
                if datalen < 0:
                    continue
                data = bytes(random.randrange(256) for _ in range(datalen))
                path = os.path.join(tmpdir, "x.bin")
                with open(path, "wb") as f:
                    f.write(data)
                py = hashlib.sha1(prefix + data).hexdigest()
                proc = subprocess.run([exe, "sig", "--rgba", path, "--width", str(w),
                                       "--height", str(h)],
                                      capture_output=True, text=True, encoding="utf-8")
                cpp = json.loads(proc.stdout)["signature"]
                checked += 1
                if py != cpp:
                    bad.append(f"w={w} h={h} datalen={datalen}: py={py} cpp={cpp}")

    print(f"[sig] 校验 {checked} 例")
    if bad:
        print(f"\n===== sig 对拍失败 {len(bad)} 项 =====")
        for line in bad[:20]:
            print(line)
        return 1
    print("\n[OK] RGBA 去重签名（SHA-1）对拍一致")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())