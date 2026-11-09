"""AI image history, reuse, pixel viewing and lifetime through actual ImGui controls.

All documents/images are isolated under tests/out. CLI turns are simulated;
the clipboard case writes a Windows DIB and exercises the real Ctrl+V handler.
"""
import argparse
import ctypes
import hashlib
import io
import json
import os
from pathlib import Path
import shutil

from PIL import Image, ImageDraw
import gui_ai_panel as panel
import gui_workspace_tabs as tabs
from gui_list_view import hover_click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_images"
action = panel.action


def messages(report):
    return [m for rows in report["ai"]["histories"].values() for m in rows]


def sent_images(report):
    return [a for m in messages(report) for a in m["attachments"]]


def drafts(report):
    return [a for rows in report["ai"]["attachments"].values() for a in rows]


def states(report):
    return [e for e in report["events"] if e["op"] == "ai-test-state"]


def expect(value, detail=""):
    assert value, detail


def image_clipboard(path):
    image = Image.open(path).convert("RGB")
    stream = io.BytesIO(); image.save(stream, "BMP"); data = stream.getvalue()[14:]
    user, kernel = ctypes.windll.user32, ctypes.windll.kernel32
    kernel.GlobalAlloc.restype = ctypes.c_void_p
    kernel.GlobalAlloc.argtypes = [ctypes.c_uint, ctypes.c_size_t]
    kernel.GlobalLock.restype = ctypes.c_void_p
    kernel.GlobalLock.argtypes = [ctypes.c_void_p]
    kernel.GlobalUnlock.argtypes = [ctypes.c_void_p]
    user.SetClipboardData.restype = ctypes.c_void_p
    user.SetClipboardData.argtypes = [ctypes.c_uint, ctypes.c_void_p]
    assert user.OpenClipboard(None)
    try:
        assert user.EmptyClipboard()
        memory = kernel.GlobalAlloc(2, len(data)); assert memory
        pointer = kernel.GlobalLock(memory); assert pointer
        ctypes.memmove(pointer, data, len(data)); kernel.GlobalUnlock(memory)
        assert user.SetClipboardData(8, memory)
    finally:
        user.CloseClipboard()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--case", default="", help="Run only case names containing this text")
    parser.add_argument("--keep-going", action="store_true")
    args = parser.parse_args()
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    os.environ["PREFAB_TEST_DISABLE_SFX_WARMUP"] = "1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(OUT / "node_clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "node_bridge")
    panel.OUT = tabs.OUT = OUT
    panel.PREFABS = OUT / "中文图片工程/assets/Prefab"
    panel.WORKING = panel.PREFABS / "Working.prefab"
    panel.OTHER = panel.PREFABS / "Other.prefab"
    images = OUT / "images"; images.mkdir(parents=True, exist_ok=True)
    large = images / "原始参考图.png"
    canvas = Image.new("RGB", (2048, 1536), (45, 65, 90)); draw = ImageDraw.Draw(canvas)
    draw.rectangle((400, 300, 900, 700), fill=(240, 80, 40)); canvas.save(large)
    tiny = images / "tiny.png"; Image.new("RGB", (8, 8), "red").save(tiny)
    tall = images / "竖图.jpg"; Image.new("RGB", (60, 800), "green").save(tall)
    source = images / "可变源文件.png"
    paths = []
    for i in range(16):
        p = images / f"图{i}.png"; Image.new("RGB", (112, 78), (10 * i, 80, 160)).save(p); paths.append(p)
    big = []
    for i in range(5):
        p = images / f"大附件{i}.png"; Image.new("RGB", (1536, 1024), (i * 30, 80, 120)).save(p, compress_level=0); big.append(p)
    original_hash = hashlib.sha256(large.read_bytes()).hexdigest()

    def reset():
        panel.reset_files(); shutil.copyfile(large, source)
    tabs.reset_files = reset
    count = 0
    failures = []

    def run(name, actions, verify, frames=48, scale=1, clipboard=False):
        nonlocal count
        if args.case and args.case not in name:
            return
        if clipboard:
            image_clipboard(tiny)
        try:
            report = tabs.run(args.exe, name, actions, frames=frames, scale=scale, root=panel.PREFABS, source=panel.WORKING)
            assert json.loads(panel.WORKING.read_text(encoding="utf-8")) == panel.fixture()
            assert not report["sfxEngines"], "Attachment tests must not launch the native client engine"
            verify(report); count += 1
        except AssertionError:
            if not args.keep_going:
                raise
            failures.append(name); print("FAILED", name, flush=True)

    def seed(files=(source,)):
        return [action(2, "ai-config"), action(4, "drop-files", target="ai-input", paths=list(map(str, files))),
                action(6, "ai-prompt", text="根据参考图修改"), action(8, "ai-test-begin"), action(10, "ai-test-complete")]

    def snapshot_check(r):
        expect(sent_images(r)[0]["hash"] == original_hash)
        expect(r["ai"]["attachmentPreviewLoaded"] and r["ai"]["attachmentPreviewSize"] == [2048, 1536])
        expect(r["ai"]["imagePreview"]["zoom"] <= 1)
    run("history_survives_deleted_source", seed() + [action(12, "external-remove", path=str(source))] +
        hover_click(16, "ai-history-image:1:1"), snapshot_check)
    run("history_survives_replaced_source", seed() + [action(12, "external-copy", source=str(tiny), path=str(source))] +
        hover_click(16, "ai-history-image:1:1"), snapshot_check)

    refreshed = [action(2, "ai-config"), action(4, "drop-files", target="ai-input", paths=[str(source)]),
        action(6, "external-copy", source=str(tiny), path=str(source)), action(8, "ai-test-begin"), action(10, "ai-test-complete")]
    run("send_refreshes_file_and_thumbnail", refreshed + hover_click(16, "ai-history-image:1:1"),
        lambda r: expect(sent_images(r)[0]["hash"] == hashlib.sha256(tiny.read_bytes()).hexdigest() and r["ai"]["attachmentPreviewSize"] == [8, 8]))

    def reuse_check(r):
        expect(len(drafts(r)) == 2 and "下一轮草稿" in r["ai"]["drafts"].values())
        expect(drafts(r)[1]["imageId"] == sent_images(r)[0]["imageId"] and drafts(r)[1]["id"] != sent_images(r)[0]["id"])
        expect("已在草稿中" in r["ai"]["attachmentNotices"].values())
    run("reuse_appends_and_deduplicates", seed() + [action(12, "ai-prompt", text="下一轮草稿"),
        action(14, "drop-files", target="ai-input", paths=[str(tiny)])] + hover_click(18, "ai-history-reuse:1:1") +
        hover_click(23, "ai-history-reuse:1:1"), reuse_check)
    run("preview_reuse_keeps_image_after_removing_draft", seed() + hover_click(14, "ai-history-image:1:1") +
        hover_click(18, "ai-image-reuse") + hover_click(22, "ai-image-close") +
        [action(24, "hover", target="ai-attachments"), action(25, "wheel", horizontal=-100)] +
        hover_click(28, "ai-attachment-remove:2") + [action(30, "ai-test-state")] +
        hover_click(34, "ai-history-image:1:1"), lambda r: expect(not drafts(r) and r["ai"]["attachmentPreviewLoaded"]))

    cycles = seed()
    for i in range(3):
        f = 16 + 18 * i
        cycles += [action(f - 4, "hover", target="ai-history"), action(f - 3, "wheel", ticks=100)] + hover_click(f, "ai-history-reuse:1:1") + [action(f + 4, "ai-test-begin"), action(f + 6, "ai-test-complete")]
    run("multiple_sends_share_encoded_bytes", cycles, lambda r: expect(len(sent_images(r)) == 4 and
        len({a["imageId"] for a in sent_images(r)}) == 1 and r["ai"]["imageStorage"]["images"] == 1 and
        r["ai"]["imageStorage"]["bytes"] == large.stat().st_size), frames=70)

    run("count_limit_does_not_modify_draft", seed() + [action(12, "drop-files", target="ai-input", paths=list(map(str, paths)))] +
        hover_click(16, "ai-history-reuse:1:1"), lambda r: expect(len(drafts(r)) == 16 and any("16" in n for n in r["ai"]["attachmentNotices"].values())))
    run("byte_limit_does_not_modify_draft", seed([big[0]]) + [action(12, "drop-files", target="ai-input", paths=list(map(str, big[1:])))] +
        hover_click(16, "ai-history-reuse:1:1"), lambda r: expect(len(drafts(r)) == 4 and any("20 MiB" in n for n in r["ai"]["attachmentNotices"].values())))

    run("reuse_while_running_only_prepares_next_turn", seed()[:-1] + hover_click(14, "ai-history-reuse:1:1"),
        lambda r: expect(r["ai"]["busy"] and len(drafts(r)) == 1 and len(sent_images(r)) == 1))
    for mode in ("failure", "stop"):
        end = action(10, "ai-test-complete", success=False) if mode == "failure" else action(10, "ai-test-end")
        run("history_after_" + mode, seed()[:-1] + [end] + hover_click(16, "ai-history-image:1:1"), snapshot_check)
    run("synchronous_failure_keeps_draft_without_user_message", seed()[:2] + [action(6, "ai-config", exe=str(OUT / "missing.exe")),
        action(8, "ai-start")], lambda r: expect(len(drafts(r)) == 1 and not any(m["role"] == "你" for m in messages(r))))

    run("new_conversation_closes_preview", seed() + hover_click(14, "ai-history-image:1:1") + [action(20, "ai-new-chat")],
        lambda r: expect(not r["ai"]["attachmentPreviewOpen"] and not r["ai"]["imagePreview"]["retiredTextures"] and len(sent_images(r)) == 1))
    run("new_workspace_closes_preview", seed() + hover_click(14, "ai-history-image:1:1") + [action(20, "new-tab", path=str(panel.OTHER))],
        lambda r: expect(not r["ai"]["attachmentPreviewOpen"] and r["activeWorkspace"] == 2))

    def zoom_check(r):
        events = states(r); fit, actual, zoomed, dragged, reset = [e["ai"]["imagePreview"] for e in events]
        expect(fit["zoom"] == fit["fitZoom"] < 1)
        expect(actual["zoom"] == 1 and zoomed["zoom"] > 1)
        # The off-center pixel under the cursor must remain fixed when zooming.
        ratio = zoomed["zoom"] / actual["zoom"]
        expect(abs(zoomed["pan"][0] - zoomed["area"][0] * .1 * (1 - ratio)) < 2)
        expect(dragged["pan"] != zoomed["pan"])
        expect(reset["zoom"] == reset["fitZoom"] and reset["pan"] == [0, 0])
    run("zoom_anchor_drag_and_fit", seed() + hover_click(14, "ai-history-image:1:1") + [action(17, "ai-test-state")] +
        hover_click(20, "ai-image-actual") + [action(23, "ai-test-state"), action(25, "hover", target="ai-image-canvas", x=.6, y=.5),
        action(26, "wheel", ticks=2), action(29, "ai-test-state"), action(31, "click", target="ai-image-canvas", x=.5, y=.5),
        action(33, "hover", target="ai-image-canvas", x=.7, y=.7), action(35, "release", target="ai-image-canvas", x=.7, y=.7),
        action(37, "ai-test-state")] + hover_click(40, "ai-image-fit") + [action(43, "ai-test-state")], zoom_check, frames=48)
    run("escape_releases_original_texture", seed() + hover_click(14, "ai-history-image:1:1") + tabs.key(20, "escape"),
        lambda r: expect(not r["ai"]["attachmentPreviewLoaded"] and not r["ai"]["imagePreview"]["retiredTextures"]))
    run("preview_error_is_persistent_and_retryable", seed() + [action(12, "ai-test-image-error")] +
        hover_click(16, "ai-history-image:1:1") + hover_click(22, "ai-image-retry"), lambda r: expect(
            bool(r["ai"]["imagePreview"]["error"]) and not r["ai"]["attachmentPreviewLoaded"] and "ai-image-retry" in r["controls"]))

    for scale in (1, 1.5, 2):
        def layout_check(r):
            controls = r["controls"]; bounds = controls["ai-history"]
            cards = [controls[f"ai-history-image:1:{i}"] for i in (1, 2, 3)]
            reuse = [controls[f"ai-history-reuse:1:{i}"] for i in (1, 2, 3)]
            expect(all(bounds[0] <= a[0] < a[2] <= b[0] < b[2] <= bounds[2] for a, b in zip(cards, reuse)))
            expect(all(abs(a[3] - a[1] - 28 * scale) <= 1 and a[1] == b[1] for a, b in zip(cards, reuse)))
            expect(cards[2][1] > cards[0][1], "chips should wrap")
        run("wrapped_chips_" + str(scale), [action(1, "list-panel", width=240)] + seed([tiny, tall, large]), layout_check, scale=scale)
        def scrolled_draft(r):
            c = r["controls"]; row, last = c["ai-attachments"], c["ai-attachment-remove:16"]
            expect(row[0] <= last[0] < last[2] <= row[2], "last attachment must be reachable")
            expect(row[3] - row[1] <= 42 * scale and row[3] <= c["ai-input"][1])
        scroll = [action(12, "hover", target="ai-attachments"), action(13, "wheel", horizontal=-1000)]
        run("compact_draft_scroll_" + str(scale), seed(paths)[:2] + scroll, scrolled_draft, scale=scale)
        run("compact_draft_remove_last_" + str(scale), seed(paths)[:2] + scroll + hover_click(18, "ai-attachment-remove:16"),
            lambda r: expect(len(drafts(r)) == 15 and not r["ai"]["attachmentPreviewOpen"]), scale=scale)
        # At 200% the completion message scrolls the image outside the history
        # viewport. Reveal it before clicking; recorded offscreen rectangles
        # otherwise hit the conversation selector above the history.
        run("actual_pixels_" + str(scale), seed([tiny]) + [action(12, "hover", target="ai-history"), action(13, "wheel", ticks=100)] +
            hover_click(16, "ai-history-image:1:1") + hover_click(22, "ai-image-actual"),
            lambda r: expect(r["ai"]["imagePreview"]["zoom"] == 1 and r["ai"]["attachmentPreviewSize"] == [8, 8]), scale=scale)


    run("clipboard_image_then_send", [action(2, "ai-config")] + hover_click(5, "ai-input") +
        [action(8, "key", key="ctrl", down=True)] + tabs.key(9, "v") + [action(11, "key", key="ctrl", down=False),
        action(14, "ai-test-begin"), action(16, "ai-test-complete")] + hover_click(20, "ai-history-image:1:1"),
        lambda r: expect(sent_images(r)[0]["name"] == "剪贴板截图.png" and r["ai"]["attachmentPreviewSize"] == [8, 8]), clipboard=True)
    run("copy_message_keeps_attachment_names", seed() + hover_click(14, "ai-message:1", button=1) +
        hover_click(18, "ai-copy-message:1"), lambda r: expect("根据参考图修改" in r["clipboard"] and source.name in r["clipboard"]))

    # Compact chips fit all 16 images in the default viewport. Use the narrow,
    # scaled layout so scrolling still exercises eviction and texture re-upload.
    cache_seed = [action(1, "ai-test-thumbnail-budget", bytes=65536), action(1, "list-panel", width=240)] + seed(paths)
    run("thumbnail_cache_stays_bounded", cache_seed + [action(14, "hover", target="ai-history"), action(15, "wheel", ticks=100),
        action(19, "ai-test-state"), action(23, "wheel", ticks=-100), action(27, "ai-test-state")],
        lambda r: expect(all(s["ai"]["imageStorage"]["textureBytes"] <= 65536 for s in states(r)) and
            r["ai"]["imageStorage"]["uploads"] > 2), scale=2)
    assert not failures, failures
    print(f"All {count} AI image history checks passed.", flush=True)


if __name__ == "__main__":
    main()
