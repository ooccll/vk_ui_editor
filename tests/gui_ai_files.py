"""File attachments through native clipboard/drop messages and actual ImGui controls.

Only the OS file picker result and AI reply are simulated. Sending, decoding,
draft/history lifetime and payload construction use production code.
"""
import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import time

import gui_ai_panel as panel
import gui_workspace_tabs as tabs
from gui_list_view import hover_click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_files"
action = panel.action


def clipboard(data, fmt):
    user, kernel = ctypes.windll.user32, ctypes.windll.kernel32
    kernel.GlobalAlloc.restype = ctypes.c_void_p
    kernel.GlobalAlloc.argtypes = [ctypes.c_uint, ctypes.c_size_t]
    kernel.GlobalLock.restype = ctypes.c_void_p
    kernel.GlobalLock.argtypes = [ctypes.c_void_p]
    kernel.GlobalUnlock.argtypes = [ctypes.c_void_p]
    user.SetClipboardData.restype = ctypes.c_void_p
    user.SetClipboardData.argtypes = [ctypes.c_uint, ctypes.c_void_p]
    for attempt in range(100):
        if user.OpenClipboard(None): break
        time.sleep(0.02)
    else: raise RuntimeError("Clipboard is locked by another application")
    try:
        assert user.EmptyClipboard()
        memory = kernel.GlobalAlloc(2, len(data)); assert memory
        pointer = kernel.GlobalLock(memory); assert pointer
        ctypes.memmove(pointer, data, len(data)); kernel.GlobalUnlock(memory)
        assert user.SetClipboardData(fmt, memory)
    finally:
        user.CloseClipboard()


def clipboard_text(text):
    clipboard((text + "\0").encode("utf-16-le"), 13)


def clipboard_files(paths):
    clipboard(struct.pack("IiiII", 20, 0, 0, 0, 1) +
              ("\0".join(map(str, paths)) + "\0\0").encode("utf-16-le"), 15)


def attachments(r, history=False):
    if history:
        return [a for rows in r["ai"]["histories"].values() for m in rows for a in m["attachments"]]
    return [a for rows in r["ai"]["attachments"].values() for a in rows]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--case", default="")
    args = parser.parse_args()
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    os.environ["PREFAB_TEST_DISABLE_SFX_WARMUP"] = "1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(OUT / "node_clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "node_bridge")
    panel.OUT = tabs.OUT = OUT
    panel.PREFABS = OUT / "中文 附件工程/assets/Prefab"
    panel.WORKING = panel.PREFABS / "Working.prefab"
    panel.OTHER = panel.PREFABS / "Other.prefab"
    folder = OUT / "文件 夹"; folder.mkdir(parents=True, exist_ok=True)
    original_image = Path.home() / "Downloads/feedback.png"
    original_json = Path.home() / "Downloads/这个是动态加载预制，已有预制.json"
    image, text = folder / "feedback.png", folder / "这个是动态加载预制，已有预制.json"
    # Use the reported files when present; keep the suite portable.
    if original_image.exists() and original_json.exists():
        shutil.copyfile(original_image, image); contents = original_json.read_bytes().decode("utf-8")
    else:
        from PIL import Image
        Image.new("RGB", (48, 48), "green").save(image)
        contents = '{"annotations":[{"text":"动态加载预制，已有预制"}]}'
    image_hash = hashlib.sha256(image.read_bytes()).hexdigest()
    changed = folder / "changed.json"; changed.write_text('{"changed":"新内容"}', encoding="utf-8")
    unsupported = folder / "document.pdf"; unsupported.write_bytes(b"%PDF-1.0")
    binary = folder / "binary.txt"; binary.write_bytes(b"hello\0binary")
    huge = folder / "huge.txt"; huge.write_bytes(b"a" * (1024 * 1024 + 1))
    big = [folder / f"budget{i}.txt" for i in range(3)]
    for path in big: path.write_bytes(b"a" * (800 * 1024))
    gbk = folder / "旧编码.txt"; gbk.write_bytes("中文标注".encode("gb18030"))
    utf16 = folder / "UTF16.txt"; utf16.write_bytes("中文标注".encode("utf-16"))

    def reset():
        panel.reset_files(); text.write_bytes(contents.encode("utf-8"))
    tabs.reset_files = reset
    count = 0
    def run(name, actions, verify, scale=1):
        nonlocal count
        if args.case and args.case not in name: return
        r = tabs.run(args.exe, name, actions, frames=max(44, max(a["frame"] for a in actions)+8),
                     scale=scale, root=panel.PREFABS, source=panel.WORKING)
        verify(r)
        assert not r["sfxEngines"], "Attachment tests must not launch the native client engine"
        assert json.loads(panel.WORKING.read_text(encoding="utf-8")) == panel.fixture()
        count += 1

    def check(value): assert value
    def sent(r):
        files = attachments(r, True)
        assert len(files) == 2 and files[0]["hash"] == image_hash
        assert files[1]["text"] == contents and files[1]["kind"] == "text"
        payload = r["ai"]["sentPrompt"]
        block = payload[payload.index('[{"name"'):payload.rfind(']')+1]
        assert json.loads(block) == [{"name": text.name, "content": contents}]
        assert r["ai"]["sentImageCount"] == 1
        assert not attachments(r)

    setup = [action(2, "ai-config")]
    drop = [action(4, "drop-files", target="ai-input", paths=[str(image), str(text)])]
    send = [action(14, "ai-test-begin"), action(16, "ai-test-complete")]
    for scale in (1, 1.5, 2):
        def compact_draft(r):
            c = r["controls"]; row, entry = c["ai-attachments"], c["ai-input"]
            first, second = c["ai-attachment:1"], c["ai-attachment:2"]
            assert c["ai-auto-context"][3] < c["ai-composer"][1] < row[1]
            assert c["ai-context-prefab"][1] >= c["ai-auto-context"][1]
            assert first[1] == second[1] and abs(first[3] - first[1] - 28 * scale) <= 1
            assert row[3] - row[1] <= 42 * scale and row[3] <= entry[1]
            assert first[2] <= c["ai-attachment-remove:1"][0]
            assert c["ai-attachment-remove:2"][2] - second[0] <= 160 * scale + 1
            assert not r["ai"]["attachmentPreviewOpen"]
        run(f"compact_mixed_draft_{scale}", setup + drop, compact_draft, scale)
        def compact_history(r):
            c = r["controls"]; bounds = c["ai-history"]
            for i in (1, 2):
                chip, reuse = c[f"ai-history-image:1:{i}"], c[f"ai-history-reuse:1:{i}"]
                assert abs(chip[3] - chip[1] - 28 * scale) <= 1
                assert bounds[0] <= chip[0] < chip[2] <= reuse[0] < reuse[2] <= bounds[2]
                assert chip[1] == reuse[1] and chip[3] == reuse[3]
            assert not any(k.startswith("ai-attachment:") for k in c)
            assert "ai-attachments" not in c and c["ai-auto-context"][3] < c["ai-composer"][1]
        run(f"compact_mixed_history_{scale}", setup + drop + send, compact_history, scale)
        def wide_draft(r):
            compact_draft(r)
            c = r["controls"]; row = c["ai-attachments"]
            assert abs(row[3] - row[1] - 28 * scale) <= 1
            assert c["ai-attachment-remove:2"][2] <= row[2]
        run(f"compact_wide_draft_{scale}", [action(1, "list-panel", width=800 * scale)] + setup + drop, wide_draft, scale)
    paste = hover_click(5, "ai-input") + [action(8, "key", key="ctrl", down=True)] + tabs.key(9, "v") + [action(11, "key", key="ctrl", down=False)]
    for scale in (1, 1.5, 2): run(f"drop_mixed_{scale}", setup + drop + send, sent, scale)
    if not args.case or args.case in "clipboard_files":
        clipboard_files([image, text]); run("clipboard_files", setup + paste + send, sent)
    if not args.case or args.case in "clipboard_paths":
        clipboard_text(f'"{image}"、"{text}"'); run("clipboard_paths", setup + paste + send, sent)
    if not args.case or args.case in "clipboard_newline_paths":
        clipboard_text(f'"{image}"\r\n"{text}"'); run("clipboard_newline_paths", setup + paste + send, sent)
    run("choose_files", setup + [action(3, "ai-file-choice", paths=[str(image), str(text)])] +
        hover_click(5, "ai-plus") + send, sent)
    if not args.case or args.case in "ordinary_text_paste": clipboard_text("普通文字，不应变成附件")
    run("ordinary_text_paste", setup + paste, lambda r: check(not attachments(r) and "普通文字，不应变成附件" in r["ai"]["drafts"].values()))
    directory_with_extension = folder / "目录.txt"
    directory_with_extension.mkdir(exist_ok=True)
    unc_directory = r"\\10.11.8.239\剑网3ui共享库\共享软件\剑网三界面辅助工具\skills\prefab-editor-cli"
    for name, value in [
        ("unc_directory", unc_directory),
        ("quoted_unc_directory", f'"{unc_directory}"'),
        ("local_directory", str(folder.resolve())),
        ("directory_with_extension", str(directory_with_extension.resolve())),
        ("missing_file", str((folder / "不存在.txt").resolve())),
        ("unsupported_file", str(unsupported.resolve())),
        ("mixed_file_and_directory", f'"{text.resolve()}"\r\n"{folder.resolve()}"'),
    ]:
        name = "clipboard_text_" + name
        if args.case and args.case not in name:
            continue
        clipboard_text(value)
        # ImGui normalizes CRLF to LF; preserve all other clipboard characters.
        expected = value.replace("\r\n", "\n")
        def preserved_text(r):
            assert not attachments(r) and expected in r["ai"]["drafts"].values(), r["ai"]["drafts"]
            assert not any(r["ai"]["attachmentNotices"].values())
        run(name, setup + paste, preserved_text)
    if not args.case or args.case in "paths_not_inserted_as_text": clipboard_text(f'"{text}"')
    run("paths_not_inserted_as_text", setup + paste, lambda r: check(len(attachments(r)) == 1 and all(not v for v in r["ai"]["drafts"].values())))
    run("text_preview", setup + drop + send + hover_click(20, "ai-history-image:1:2"),
        lambda r: check(r["ai"]["attachmentPreviewOpen"] and "ai-text-content" in r["controls"]))
    run("history_snapshot_reuse", setup + drop + send + [action(18, "external-remove", path=str(text))] +
        hover_click(22, "ai-history-reuse:1:2"), lambda r: check(attachments(r)[0]["text"] == contents and not attachments(r)[0]["path"]))
    run("refresh_at_send", setup + drop + [action(9, "external-copy", source=str(changed), path=str(text))] + send,
        lambda r: check(attachments(r, True)[1]["text"] == changed.read_text(encoding="utf-8")))
    run("deleted_file_keeps_draft", setup + drop + [action(9, "external-remove", path=str(text))] + send[:1],
        lambda r: check(len(attachments(r)) == 2 and not attachments(r, True)))
    run("synchronous_failure_keeps_draft", setup + drop + [action(9, "ai-config", exe=str(OUT / "missing.exe")), action(14, "ai-start")],
        lambda r: check(len(attachments(r)) == 2 and not attachments(r, True)))
    run("duplicates", setup + drop + [action(8, "drop-files", target="ai-input", paths=[str(text).upper()])],
        lambda r: check(len(attachments(r)) == 2 and any("已在草稿中" in n for n in r["ai"]["attachmentNotices"].values())))
    run("batch_errors_preserved", setup + [action(4, "drop-files", target="ai-input", paths=list(map(str, [unsupported, image, binary, huge, text, folder])))],
        lambda r: check(len(attachments(r)) == 2 and all(any(p.name in n for n in r["ai"]["attachmentNotices"].values()) for p in [unsupported, binary, huge, folder])))
    run("text_budget", setup + [action(4, "drop-files", target="ai-input", paths=list(map(str, big)))],
        lambda r: check(len(attachments(r)) == 2 and any("2 MiB" in n for n in r["ai"]["attachmentNotices"].values())))
    run("legacy_text_encodings", setup + [action(4, "drop-files", target="ai-input", paths=[str(gbk), str(utf16)])] + send,
        lambda r: check(len(attachments(r, True)) == 2 and all(a["text"] == "中文标注" for a in attachments(r, True))))
    run("popup_blocks_drop", setup + hover_click(5, "ai-model") + [action(9, "drop-files", target="ai-input", paths=[str(text)])],
        lambda r: check(not attachments(r) and any("关闭弹窗" in n for n in r["ai"]["attachmentNotices"].values())))
    run("new_chat_isolated", setup + drop + [action(9, "ai-new-chat"), action(12, "ai-test-begin"), action(14, "ai-test-complete")],
        lambda r: check(len(attachments(r)) == 2 and not attachments(r, True) and r["ai"]["sentImageCount"] == 0))
    run("async_failure_restores_files", setup + drop + send[:1] + [action(16, "ai-test-complete", success=False)],
        lambda r: check(len(attachments(r)) == 2 and attachments(r)[1]["text"] == contents and not attachments(r)[1]["path"]))
    run("text_remove", setup + drop + [action(6, "hover", target="ai-attachments"), action(7, "wheel", horizontal=-100)] +
        hover_click(11, "ai-attachment-remove:2"),
        lambda r: check(len(attachments(r)) == 1 and attachments(r)[0]["kind"] == "image" and not r["ai"]["attachmentPreviewOpen"]))
    run("text_preview_reuse", setup + drop + send + hover_click(20, "ai-history-image:1:2") +
        hover_click(25, "ai-text-reuse") + hover_click(30, "ai-text-close"),
        lambda r: check(len(attachments(r)) == 1 and attachments(r)[0]["text"] == contents and not r["ai"]["attachmentPreviewOpen"]))
    run("new_workspace_isolated", setup + drop + [action(9, "new-tab", path=str(panel.OTHER)), action(13, "ai-config"),
        action(16, "drop-files", target="ai-input", paths=[str(gbk)]), action(20, "ai-test-begin"), action(22, "ai-test-complete")],
        lambda r: check(len(attachments(r)) == 2 and len(attachments(r, True)) == 1 and attachments(r, True)[0]["name"] == gbk.name))
    print(f"All {count} AI file attachment checks passed.", flush=True)


if __name__ == "__main__": main()
