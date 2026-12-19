"""Exercise the released Windows editor through its public stdio MCP entry point."""
import argparse
import base64
import ctypes as ct
from ctypes import wintypes as wt
import json
import os
from pathlib import Path
from queue import Queue
import subprocess
from tempfile import TemporaryDirectory, TemporaryFile
from threading import Thread
from time import monotonic, sleep

from gui_inspector_edit import fixture


ROOT = Path(__file__).resolve().parents[1]
KERNEL = ct.WinDLL("kernel32", use_last_error=True)
USER = ct.WinDLL("user32", use_last_error=True)
KERNEL.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
KERNEL.OpenProcess.restype = wt.HANDLE
KERNEL.QueryFullProcessImageNameW.argtypes = [wt.HANDLE, wt.DWORD, wt.LPWSTR, ct.POINTER(wt.DWORD)]
KERNEL.WaitForSingleObject.argtypes = [wt.HANDLE, wt.DWORD]
KERNEL.CloseHandle.argtypes = [wt.HANDLE]
KERNEL.WaitNamedPipeW.argtypes = [wt.LPCWSTR, wt.DWORD]
ENUM_WINDOWS = ct.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
USER.EnumWindows.argtypes = [ENUM_WINDOWS, wt.LPARAM]
USER.GetWindowThreadProcessId.argtypes = [wt.HWND, ct.POINTER(wt.DWORD)]
USER.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]


def close_editor(pid, exe):
    process = KERNEL.OpenProcess(0x101000, False, pid)
    assert process, f"Editor {pid} exited with its stdio client"
    try:
        path = ct.create_unicode_buffer(32768)
        size = wt.DWORD(len(path))
        assert KERNEL.QueryFullProcessImageNameW(process, 0, path, ct.byref(size))
        assert os.path.normcase(path.value) == os.path.normcase(str(exe)), path.value

        @ENUM_WINDOWS
        def close(hwnd, _):
            owner = wt.DWORD()
            USER.GetWindowThreadProcessId(hwnd, ct.byref(owner))
            if owner.value == pid:
                USER.PostMessageW(hwnd, 0x0010, 0, 0)  # WM_CLOSE
            return True

        USER.EnumWindows(close, 0)
        assert KERNEL.WaitForSingleObject(process, 15000) == 0, f"Editor {pid} did not close"
    finally:
        KERNEL.CloseHandle(process)


class Mcp:
    def __init__(self, exe, env, *args):
        self.exe = exe
        self.env = env
        self.args = args
        self.pid = None
        self.request_id = 0

    def __enter__(self):
        self.stderr = TemporaryFile()
        self.process = subprocess.Popen(
            [self.exe, "--mcp-stdio", *self.args], env=self.env, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=self.stderr, text=True, encoding="utf-8",
            creationflags=subprocess.CREATE_NO_WINDOW,
        )
        self.responses = Queue()
        self.reader = Thread(target=self.read_output)
        self.reader.start()
        return self

    def __exit__(self, *_):
        self.process.stdin.close()
        try:
            self.process.wait(timeout=15)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait(timeout=10)
        self.reader.join(timeout=5)
        self.process.stdout.close()
        self.stderr.close()
        if self.pid:
            close_editor(self.pid, self.exe)

    def read_output(self):
        for line in self.process.stdout:
            self.responses.put(line)
        self.responses.put(None)

    def rpc(self, method, **params):
        self.request_id += 1
        request = {"jsonrpc": "2.0", "id": self.request_id, "method": method, "params": params}
        self.process.stdin.write(json.dumps(request) + "\n")
        self.process.stdin.flush()
        line = self.responses.get(timeout=55)
        if line is None:
            self.stderr.seek(0)
            raise RuntimeError(self.stderr.read().decode("utf-8", errors="replace"))
        response = json.loads(line)
        assert response.get("id") == self.request_id and "error" not in response, response
        return response["result"]

    def initialize(self):
        init = self.rpc("initialize", protocolVersion="2025-06-18",
                        clientInfo={"name": "integration-test", "version": "1"}, capabilities={})
        assert init["serverInfo"]["name"] == "prefab-editor", init
        self.process.stdin.write('{"jsonrpc":"2.0","method":"notifications/initialized"}\n')
        self.process.stdin.flush()

    def tool(self, name, **arguments):
        result = self.rpc("tools/call", name="prefab_" + name, arguments=arguments)
        blocks = result["content"]
        return json.loads(blocks[-1]["text"]), blocks[:-1]

    def success(self, name, **arguments):
        result, _ = self.tool(name, **arguments)
        assert result["ok"], result
        return result


def screenshot(client, scope):
    result, images = client.tool("capture_screenshot", **scope)
    assert result["ok"] and len(images) == 1 and images[0]["mimeType"] == "image/png", result
    png = base64.b64decode(images[0]["data"], validate=True)
    assert png[:8] == b"\x89PNG\r\n\x1a\n" and len(png) > 100


def verify_attach(exe, env, prefab):
    gui = subprocess.Popen([exe, "--no-state", "--prefab-root", prefab.parent,
                            "--open", prefab], env=env, creationflags=subprocess.CREATE_NO_WINDOW)
    try:
        pipe = rf"\\.\pipe\prefab-ai-external-{gui.pid}"
        deadline = monotonic() + 15
        while not KERNEL.WaitNamedPipeW(pipe, 1):
            assert gui.poll() is None and monotonic() < deadline, "Editor did not expose its MCP endpoint"
            sleep(0.05)
        with Mcp(exe, env, "--pid", str(gui.pid)) as client:
            client.initialize()
            context = client.success("get_context")
            assert context["turnId"].startswith(f"{gui.pid}:") and Path(context["path"]) == prefab, context
            assert context["permission"] == "autoEdit", context
            screenshot(client, {key: context[key] for key in ("turnId", "documentId")})
            client.success("execute_command", turnId=context["turnId"], command="application.info",
                           requestId="info", parameters={})
            # Leave the turn active to verify that disconnect releases ownership.
        with Mcp(exe, env, "--pid", str(gui.pid)) as client:
            client.initialize()
            next_context = client.success("get_context")
            assert next_context["turnId"] != context["turnId"], next_context
            client.success("finish_task", turnId=next_context["turnId"])
    finally:
        close_editor(gui.pid, exe)
        gui.wait(timeout=5)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor.exe")
    exe = parser.parse_args().exe.resolve(strict=True)
    with TemporaryDirectory(prefix="prefab-external-mcp-") as temp:
        directory = Path(temp) / "测试 Prefabs"
        directory.mkdir()
        env = dict(os.environ, LOCALAPPDATA=temp, PREFAB_AI_DISABLE_DISCOVERY="1")
        first, second = directory / "初始.prefab", Path(temp) / "第二页.prefab"
        original = json.dumps(fixture(), ensure_ascii=False)
        for file in (first, second):
            file.write_text(original, encoding="utf-8")

        verify_attach(exe, env, first)

        launched_pid = None
        try:
            with Mcp(exe, env, "--open", str(first)) as client:
                client.initialize()
                context = client.success("get_context")
                launched_pid = int(context["turnId"].split(":")[0])
                assert Path(context["path"]) == first and context["permission"] == "autoEdit", context
                tools = {item["name"] for item in client.rpc("tools/list")["tools"]}
                assert {"prefab_capture_screenshot", "prefab_apply_operations", "prefab_cancel_job"} <= tools, tools
                scope = {key: context[key] for key in ("documentId", "turnId")}
                client.success("get_tree", **scope)
                screenshot(client, scope)
                commands = client.success("get_capabilities", turnId=scope["turnId"])["commands"]
                names = {item["command"] for item in commands}
                assert {"node.query", "document.save", "export.screenshot", "atlas.list", "view.set"} <= names, names
                assert client.success("finish_task", turnId=scope["turnId"])["taskFinished"]
            with Mcp(exe, env, "--pid", str(launched_pid)) as client:
                client.initialize()
                reconnected = client.success("get_context")
                assert reconnected["turnId"].startswith(f"{launched_pid}:")
                assert Path(reconnected["path"]) == first and reconnected["permission"] == "autoEdit", reconnected
        finally:
            if launched_pid:
                close_editor(launched_pid, exe)

        with Mcp(exe, env, "--launch", "--prefab-root", str(directory)) as client:
            client.initialize()
            context = client.success("get_context")
            client.pid = int(context["turnId"].split(":")[0])
            assert context["documentId"] is None and context["permission"] == "autoEdit", context
            turn = {"turnId": context["turnId"]}
            opened = client.success("open_document", **turn, path=str(second))
            ready = client.success("wait_document", **turn, requestId=opened["requestId"])
            assert ready["ready"] and Path(ready["path"]) == second, ready
            context = client.success("get_context", documentId=ready["documentId"])
            assert Path(context["cwd"]) == second.parent, context
            scope = dict(turn, documentId=context["documentId"])
            renamed = {"op": "set_property", "object": context["root"], "path": "/_name", "value": "外部 MCP"}
            stale, _ = client.tool("apply_operations", **scope, expectedRevision=context["revision"] + 1,
                                   requestId="stale-rename", operations=[renamed])
            assert stale["error"]["code"] == "stale_revision", stale
            edit = client.success("apply_operations", **scope, expectedRevision=context["revision"],
                                  requestId="rename", operations=[renamed])
            assert second.read_text(encoding="utf-8") == original
            updated = client.success("get_context", **scope)
            assert updated["modified"] and updated["revision"] == edit["revision"], updated
            client.success("get_properties", **scope, object=context["root"])
            client.success("get_tree", **scope)
            screenshot(client, scope)
            client.success("execute_command", **scope, command="document.save", parameters={},
                           requestId="save", expectedRevision=updated["revision"])
            assert json.loads(second.read_text(encoding="utf-8"))[1]["_name"] == "外部 MCP"
            exported = directory / "外部截图.png"
            client.success("execute_command", **scope, command="export.screenshot",
                           parameters={"path": str(exported)}, requestId="export",
                           expectedRevision=updated["revision"])
            assert exported.read_bytes().startswith(b"\x89PNG\r\n\x1a\n")
            assert client.success("finish_task", **turn)["taskFinished"]
    print("PASS default full-access MCP, attach/reconnect after launch, cross-directory open, edit, save, and PNG export")


if __name__ == "__main__":
    main()
