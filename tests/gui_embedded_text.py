"""Exercise cocos text from a copied GUI executable with no adjacent runtime."""
import argparse
import hashlib
import os
import shutil
import tempfile
from pathlib import Path

import gui_gpu_preview as preview


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=preview.EXE)
    args = parser.parse_args()
    directory = preview.ROOT / "tests/out/gui_embedded_text"
    directory.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="run-", dir=directory))
    binary = root / "application/vk_ui_editor_debug.exe"
    binary.parent.mkdir(exist_ok=True)
    shutil.copyfile(args.exe, binary)
    assert not list(binary.parent.glob("*.dll"))
    expected = hashlib.sha256((preview.ROOT / "third_party/skia/libSkiaSharp.dll").read_bytes()).hexdigest()
    # Process-local environment only; the user's normal runtime cache is untouched.
    os.environ.pop("PREFAB_PREVIEW_SKIA_DLL", None)
    os.environ["LOCALAPPDATA"] = str(root / "localappdata")
    preview.EXE = binary
    preview.OUT = root / "results"
    prefab, _ = preview.fixture()
    before = prefab.read_bytes()
    dll = root / "localappdata/PrefabPreview/runtime/skia" / expected / "libSkiaSharp.dll"
    assert not dll.exists()
    for attempt in ("cold", "cached", "repaired"):
        if attempt == "repaired":
            dll.write_bytes(b"intentionally damaged test cache")
        report = preview.render(prefab, attempt, "gpu", extra=["--preview-text-backend", "cocos"])
        checkpoint = next(event for event in report["events"] if event["op"] == "preview-checkpoint")
        assert checkpoint["renderer"] == "gpu" and not checkpoint["gpuFallback"], checkpoint
        assert dll.is_file(), "embedded runtime was not extracted"
        assert hashlib.sha256(dll.read_bytes()).hexdigest() == expected
        assert prefab.read_bytes() == before
    print("PASS standalone EXE cocos text, verified extraction, cache reuse and damaged-cache repair")


if __name__ == "__main__":
    main()
