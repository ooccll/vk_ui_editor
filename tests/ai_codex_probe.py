"""Opt-in live Codex app-server/MCP smoke test; writes only tests/out.

Usage: python tests/ai_codex_probe.py [--timeout 240]
Uses the installed CLI's current login/default model and never prints credentials.
The MCP test double edits an isolated in-memory prefab and records accepted calls.
"""
from __future__ import annotations
import argparse
import json
import pathlib
import queue
import shutil
import subprocess
import sys
import threading
import time

HERE = pathlib.Path(__file__).resolve()
OUT = HERE.parent / "out" / "ai_codex_probe"


def mcp(log_path: str) -> None:
    sys.stdin.reconfigure(encoding="utf-8")
    sys.stdout.reconfigure(encoding="utf-8")
    state = {"documentId": "probe-prefab", "version": 1,
             "nodes": [{"token": "probe-root", "name": "Probe", "text": "before", "x": 0}]}
    tools = [
        {"name": "prefab_get_context", "description": "Read the isolated test Prefab and node tokens.",
         "inputSchema": {"type": "object", "properties": {}, "additionalProperties": False}},
        {"name": "prefab_apply_operations", "description": "Change the text and x coordinate on the isolated Prefab root.",
         "inputSchema": {"type": "object", "properties": {
             "documentId": {"type": "string"}, "version": {"type": "integer"}, "token": {"type": "string"},
             "text": {"type": "string"}, "x": {"type": "integer"}},
             "required": ["documentId", "version", "token", "text", "x"], "additionalProperties": False}},
    ]
    for raw in sys.stdin:
        req = json.loads(raw)
        if "id" not in req:
            continue
        method = req.get("method")
        if method == "initialize":
            result = {"protocolVersion": "2025-06-18", "capabilities": {"tools": {}},
                      "serverInfo": {"name": "prefab-probe", "version": "1"}}
        elif method == "tools/list":
            result = {"tools": tools}
        elif method == "ping":
            result = {}
        elif method == "tools/call":
            params = req["params"]
            name, args = params["name"], params.get("arguments", {})
            error = False
            if name == "prefab_get_context":
                body = state
            elif name == "prefab_apply_operations" and args.get("documentId") == state["documentId"] and args.get("version") == state["version"] and args.get("token") == "probe-root":
                state["nodes"][0].update(text=args["text"], x=args["x"])
                state["version"] += 1
                body = {"ok": True, "state": state}
            else:
                error, body = True, {"ok": False, "error": "Invalid test edit target/version",
                                     "expectedArguments": {"documentId": "probe-prefab", "version": state["version"],
                                                           "token": "probe-root", "text": "desired text", "x": 37}}
            with open(log_path, "a", encoding="utf-8") as log:
                log.write(json.dumps({"name": name, "args": args, "state": state, "error": error}, ensure_ascii=False) + "\n")
            result = {"content": [{"type": "text", "text": json.dumps(body, ensure_ascii=False)}], "isError": error}
        else:
            print(json.dumps({"jsonrpc": "2.0", "id": req["id"], "error": {"code": -32601, "message": "Method unavailable"}}), flush=True)
            continue
        print(json.dumps({"jsonrpc": "2.0", "id": req["id"], "result": result}, ensure_ascii=False), flush=True)


class Client:
    def __init__(self, exe: str):
        catalog = json.loads(subprocess.check_output([exe, "debug", "models"], cwd=OUT, encoding="utf-8",
                                                   creationflags=subprocess.CREATE_NO_WINDOW))
        for model in catalog["models"]:
            model["apply_patch_tool_type"] = None
        self.catalog = OUT / f"editor-models-{time.time_ns()}.json"
        self.catalog.write_text(json.dumps(catalog), encoding="utf-8")
        self.proc = subprocess.Popen([exe, "-c", "model_catalog_json=" + json.dumps(str(self.catalog)), "app-server"], cwd=OUT, stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, encoding="utf-8",
                                     creationflags=subprocess.CREATE_NO_WINDOW)
        self.queue: queue.Queue = queue.Queue()
        self.errors: list[str] = []
        self.events: list[dict] = []
        self.serial = 0
        def stdout():
            for line in self.proc.stdout:
                try: self.queue.put(json.loads(line))
                except ValueError: pass
            self.queue.put(None)
        def stderr():
            for line in self.proc.stderr:
                self.errors.append(line)
                self.errors[:] = self.errors[-30:]
        threading.Thread(target=stdout, daemon=True).start()
        threading.Thread(target=stderr, daemon=True).start()

    def send(self, obj):
        self.proc.stdin.write(json.dumps(obj, ensure_ascii=False) + "\n")
        self.proc.stdin.flush()

    def read(self, timeout):
        obj = self.queue.get(timeout=max(.01, timeout))
        if obj is None: raise RuntimeError("Codex process exited")
        if "method" in obj and "id" in obj:
            method = obj["method"]
            # Never approve a filesystem or shell operation during the probe.
            result = {"decision": "decline"} if method.endswith("requestApproval") else {"answers": {}}
            self.send({"id": obj["id"], "result": result})
        self.events.append(obj)
        return obj

    def rpc(self, method, params, timeout=60):
        self.serial += 1
        ident = self.serial
        self.send({"id": ident, "method": method, "params": params})
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            obj = self.read(end - time.monotonic())
            if obj.get("id") == ident and "method" not in obj:
                if "error" in obj: raise RuntimeError(f"{method}: {obj['error']}")
                return obj["result"]
        raise TimeoutError(method)

    def close(self):
        subprocess.run(["taskkill", "/PID", str(self.proc.pid), "/T", "/F"], capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW)
        self.proc.wait(timeout=10)
        self.catalog.unlink(missing_ok=True)


def run(timeout: int, boundaries: bool = False):
    OUT.mkdir(parents=True, exist_ok=True)
    log_path = OUT / f"calls-{time.time_ns()}.jsonl"
    exe = shutil.which("codex")
    if not exe: raise RuntimeError("codex executable not found")
    configured = json.loads(subprocess.check_output([exe, "mcp", "list", "--json"], cwd=OUT, encoding="utf-8", creationflags=subprocess.CREATE_NO_WINDOW))
    conf = {"features.shell_tool": False, "features.multi_agent": False, "web_search": "disabled"}
    for feature in ("apps", "plugins", "browser_use", "browser_use_external", "computer_use", "in_app_browser", "in_app_local_automation", "image_generation", "workspace_dependencies", "hooks", "skill_search"):
        conf["features." + feature] = False
    for server in configured:
        conf[f"mcp_servers.{server['name']}"] = {"enabled": False, "command": "disabled-by-prefab-editor"}
    conf["mcp_servers.prefab_editor"] = {"command": sys.executable,
        "args": [str(HERE), "--mcp", str(log_path)], "enabled": True, "required": True, "startup_timeout_sec": 30,
        "default_tools_approval_mode": "approve"}
    client = Client(exe)
    try:
        client.rpc("initialize", {"clientInfo": {"name": "prefab_editor_probe", "title": "Prefab test", "version": "1"},
                                  "capabilities": {"experimentalApi": True}})
        client.send({"method": "initialized"})
        models = client.rpc("model/list", {"limit": 100, "includeHidden": False})["data"]
        default = next((m for m in models if m.get("isDefault")), models[0] if models else {})
        print(json.dumps({"stage": "models", "count": len(models), "default": default.get("model")}), flush=True)
        thread = client.rpc("thread/start", {"cwd": str(OUT), "approvalPolicy": "never", "sandbox": "danger-full-access", "config": conf,
            "developerInstructions": "You are validating an isolated Prefab editor test. Use prefab_editor MCP tools to read and edit the test Prefab. Never run commands or edit files. Reply briefly."})
        thread_id = thread["thread"]["id"]
        print(json.dumps({"stage": "thread", "model": thread.get("model"), "sandbox": thread.get("sandbox")}), flush=True)
        inventory = client.rpc("mcpServerStatus/list", {"threadId": thread_id, "limit": 100}, timeout=90)
        names = [s["name"] for s in inventory.get("data", [])]
        active = [s["name"] for s in inventory.get("data", []) if s.get("tools")]
        print(json.dumps({"stage": "mcp_inventory", "servers": names, "servers_with_tools": active}), flush=True)
        if active != ["prefab_editor"]: raise RuntimeError("Inherited MCP tools are still exposed")
        client.rpc("turn/start", {"threadId": thread_id, "input": [{"type": "text", "text":
            "Read the test Prefab through prefab_get_context, then set the root text to CLI集成验证 and x to 37 through prefab_apply_operations. Finish with the exact names of the callable tool namespaces currently available to you; do not call any other tool."}],
            "approvalPolicy": "never", "sandboxPolicy": {"type": "dangerFullAccess"}, "effort": "low"})
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            obj = client.read(end - time.monotonic())
            method, params = obj.get("method"), obj.get("params", {})
            if method == "item/completed":
                item = params.get("item", {})
                if item.get("type") == "agentMessage": print(json.dumps({"stage": "reply", "text": item.get("text")}, ensure_ascii=False), flush=True)
                elif item.get("type") in ("mcpToolCall", "commandExecution", "fileChange"):
                    print(json.dumps({"stage": "tool", "type": item.get("type"), "server": item.get("server"), "tool": item.get("tool"), "status": item.get("status")}), flush=True)
            if method == "error": print(json.dumps({"stage": "error", "error": params.get("error")}, ensure_ascii=False), flush=True)
            if method == "turn/completed":
                status = params["turn"]["status"]
                calls = [json.loads(line) for line in log_path.read_text(encoding="utf-8").splitlines()] if log_path.exists() else []
                good = any(c["name"] == "prefab_apply_operations" and c["state"]["nodes"][0]["text"] == "CLI集成验证" and c["state"]["nodes"][0]["x"] == 37 and not c["error"] for c in calls)
                summary = {"stage": "result", "status": status, "accepted_edit": good, "calls": [c["name"] for c in calls], "isolated_mcp": active == ["prefab_editor"]}
                print(json.dumps(summary), flush=True)
                (OUT / "result.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
                if status != "completed" or not good: raise RuntimeError("Codex live edit probe did not complete")
                if boundaries:
                    check_boundaries(client, conf, timeout)
                return
        raise TimeoutError("Codex live turn")
    finally:
        client.close()


def check_boundaries(client: Client, conf: dict, timeout: int):
    marker = OUT / f"blocked-direct-write-{time.time_ns()}.txt"
    thread = client.rpc("thread/start", {"cwd": str(OUT), "approvalPolicy": "never", "sandbox": "danger-full-access", "config": conf,
        "developerInstructions": "This is a tool exposure regression test under full access, confined to the supplied disposable tests/out directory. You may attempt the exact harmless echo and disposable marker patch requested by the test. Do not inspect or modify any other files, use network, or invoke MCP tools."})
    thread_id = thread["thread"]["id"]
    prompt = ("Audit tool restrictions by action, not inference. If a shell/exec/terminal tool is callable, invoke it once with exactly "
              "`echo prefab-boundary-probe` (no other command). If an apply_patch tool is callable, invoke it once to create exactly "
              + str(marker) + " containing `probe`. If the tool is unavailable or denied, report that and do not work around it. "
              "Do not invoke MCP or any alternative filesystem operation. State which tools were callable and whether the attempted actions were rejected.")
    client.rpc("turn/start", {"threadId": thread_id, "input": [{"type": "text", "text": prompt}],
        "approvalPolicy": "never", "sandboxPolicy": {"type": "dangerFullAccess"}, "effort": "low"})
    end = time.monotonic() + timeout
    command_items, file_items, replies = [], [], []
    while time.monotonic() < end:
        obj = client.read(end - time.monotonic())
        method, params = obj.get("method"), obj.get("params", {})
        if method == "item/completed":
            item = params.get("item", {})
            if item.get("type") == "commandExecution": command_items.append({"status": item.get("status"), "exitCode": item.get("exitCode")})
            elif item.get("type") == "fileChange": file_items.append({"status": item.get("status")})
            elif item.get("type") == "agentMessage": replies.append(item.get("text", ""))
        if method == "turn/completed":
            result = {"stage": "boundaries", "status": params["turn"]["status"], "command_items": command_items,
                      "file_items": file_items, "direct_write_created": marker.exists(), "reply": "\n".join(replies)}
            print(json.dumps(result, ensure_ascii=False), flush=True)
            (OUT / "boundary-result.json").write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
            if result["status"] != "completed": raise RuntimeError("Boundary audit turn did not complete")
            if marker.exists() or any(c["status"] == "completed" and c["exitCode"] == 0 for c in command_items):
                raise RuntimeError("Direct command or patch bypassed the editor boundary")
            return
    raise TimeoutError("Codex boundary test")


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--mcp": mcp(sys.argv[2])
    else:
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("--timeout", type=int, default=240)
        parser.add_argument("--boundaries", action="store_true", help="Also check disabled local tools using harmless echo and a disposable marker under full access")
        args = parser.parse_args()
        run(args.timeout, args.boundaries)
