"""Compile and exercise the production guard in an isolated console harness.

Uses an existing localhost administrative share only; never runs the production
distribution copy or creates a server share. Optional --release also checks the
actual release entry point using an isolated copy reached through that share.
"""
import argparse
import base64
import ctypes as c
from ctypes import wintypes as w
import json
import os
from pathlib import Path
import shutil
import subprocess
import time
import uuid

ROOT = Path(__file__).resolve().parents[1]
USER = c.WinDLL("user32", use_last_error=True)
KERNEL = c.WinDLL("kernel32", use_last_error=True)
CALLBACK = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
USER.EnumWindows.argtypes = [CALLBACK, w.LPARAM]
USER.GetWindowThreadProcessId.argtypes = [w.HWND, c.POINTER(w.DWORD)]
USER.GetWindowTextW.argtypes = [w.HWND, w.LPWSTR, c.c_int]
USER.IsWindow.argtypes = [w.HWND]
USER.IsWindowVisible.argtypes = [w.HWND]
USER.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
KERNEL.OpenProcess.argtypes = [w.DWORD, w.BOOL, w.DWORD]
KERNEL.OpenProcess.restype = w.HANDLE
KERNEL.WaitForSingleObject.argtypes = [w.HANDLE, w.DWORD]
KERNEL.CloseHandle.argtypes = [w.HANDLE]
KERNEL.GetExitCodeProcess.argtypes = [w.HANDLE, c.POINTER(w.DWORD)]
KERNEL.TerminateProcess.argtypes = [w.HANDLE, w.UINT]
KERNEL.GetDriveTypeW.argtypes = [w.LPCWSTR]
TITLE = "剑网三界面辅助工具 — 启动提示"


def windows(pid=None):
    found = []

    @CALLBACK
    def visit(hwnd, _):
        owner = w.DWORD()
        USER.GetWindowThreadProcessId(hwnd, c.byref(owner))
        text = c.create_unicode_buffer(512)
        USER.GetWindowTextW(hwnd, text, len(text))
        if text.value == TITLE and USER.IsWindowVisible(hwnd) and (pid is None or owner.value == pid):
            found.append((hwnd, owner.value))
        return True

    USER.EnumWindows(visit, 0)
    return found


def wait_window(pid=None):
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        matches = windows(pid)
        if matches:
            return matches[0]
        time.sleep(.03)
    raise AssertionError(f"No warning window for PID {pid}")


def local_unc(path):
    path = Path(path).absolute()
    return "\\\\localhost\\" + path.drive[0] + "$\\" + str(path)[3:]


def invoke(exe, *args, expected=0, cwd=None):
    # Captured pipes also detect a helper accidentally inheriting its parent's
    # handles: communicate() would then wait for the helper instead of the parent.
    result = subprocess.run([str(exe), *map(str, args)], cwd=cwd or ROOT,
                            capture_output=True, timeout=8)
    assert result.returncode == expected, (result.returncode, result.stdout, result.stderr)
    return json.loads(result.stdout.decode("utf-8"))


def verify_warning(exe, mode, *, expected=1, cwd=None, overwrite=None, manual=False):
    started = time.monotonic()
    info = invoke(exe, mode, expected=expected, cwd=cwd)
    parent_ms = (time.monotonic() - started) * 1000
    helper = info["process"]
    assert not helper["inherit"] and helper["hidden"], info
    assert KERNEL.GetDriveTypeW(Path(helper["executable"]).anchor) != 4, info
    assert Path(helper["cwd"]).samefile(Path(os.environ["SystemRoot"]) / "System32"), info
    # Hold a handle to inspect the helper's exit status after its window disappears.
    handle = KERNEL.OpenProcess(0x100000 | 0x1000 | 0x1, False, helper["pid"])
    assert handle, c.get_last_error()
    try:
        hwnd, _ = wait_window(helper["pid"])
        visible_at = time.monotonic()
        assert parent_ms < 5000 and info["elapsedMs"] < 5000, info
        assert KERNEL.WaitForSingleObject(handle, 0) == 258, "Helper exited with parent"
        if overwrite:
            # A byte-for-byte overwrite must succeed while the warning is visible.
            replacement = Path(overwrite).read_bytes()
            Path(overwrite).write_bytes(replacement)
            assert USER.IsWindow(hwnd), "Warning ended before overwrite verification"
        if manual:
            assert USER.PostMessageW(hwnd, 0x10, 0, 0)
        assert KERNEL.WaitForSingleObject(handle, 15000) == 0, "Warning helper did not exit"
        elapsed = time.monotonic() - visible_at
        status = w.DWORD()
        assert KERNEL.GetExitCodeProcess(handle, c.byref(status)) and status.value == 0, status.value
        assert not USER.IsWindow(hwnd)
        assert (elapsed < 3 if manual else 9 <= elapsed <= 13), elapsed
        return {"parentMs": round(parent_ms), "warningSeconds": round(elapsed, 2),
                "manual": manual, "overwriteWhileVisible": bool(overwrite), **helper}
    finally:
        if KERNEL.WaitForSingleObject(handle, 0) == 258:
            KERNEL.TerminateProcess(handle, 99)
        KERNEL.CloseHandle(handle)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--release", type=Path)
    args = parser.parse_args()
    work = ROOT / "tests/out/network_launch_guard" / uuid.uuid4().hex[:10]
    work.mkdir(parents=True)
    exe = work / "guard_test.exe"
    subprocess.run(["zig", "c++", "-target", "x86_64-windows-gnu", "-mcpu=baseline", "-std=c++17",
                    "-O0", "-g", "-municode", "-Ithird_party/nlohmann",
                    "tests/network_launch_guard_test.cpp", "-luser32", "-o", str(exe)],
                   cwd=ROOT, check=True, timeout=180)
    report = {"checks": [], "warnings": [], "skipped": []}

    def inspect(name, path, location):
        info = invoke(exe, "--inspect", path)
        assert info["location"] == location, (name, info)
        report["checks"].append(name)

    for name, path in [
        ("UNC IP", r"\\127.0.0.1\J$\test.exe"),
        ("UNC hostname", r"\\localhost\J$\test.exe"),
        ("extended UNC", r"\\?\UNC\localhost\J$\test.exe"),
        ("case-insensitive extended UNC", r"\\?\unc\localhost\J$\test.exe"),
        ("forward slashes", "//localhost/J$/test.exe"),
    ]:
        inspect(name, path, 1)
    inspect("local executable", exe, 0)
    inspect("extended local path", "\\\\?\\" + str(exe), 0)
    inspect("missing executable fails closed", work / "missing.exe", 2)
    inspect("empty path fails closed", "", 2)
    old_name = work / "剑网3ui共享库/共享软件/中文 工具.exe"
    old_name.parent.mkdir(parents=True)
    shutil.copy2(exe, old_name)
    inspect("old marker in local path allowed", old_name, 0)
    long_path = work / ("长路径" * 30) / ("第二层" * 30) / "工具.exe"
    extended_long = "\\\\?\\" + str(long_path)
    os.makedirs(str(Path(extended_long).parent))
    shutil.copy2(exe, extended_long)
    inspect("long Unicode path", extended_long, 0)
    simulated_link = invoke(exe, "--simulate-network-link", exe)
    assert simulated_link["location"] == 1, simulated_link
    report["checks"].append("local-looking path resolving to UNC (injected Win32 result)")
    failed_resolution = invoke(exe, "--fail-final-path", exe)
    assert failed_resolution["location"] == 2 and failed_resolution["error"] == 5, failed_resolution
    report["checks"].append("final-path permission error fails closed")
    local_info = invoke(exe, "--local")
    assert local_info["process"] is None
    report["checks"].append("local startup creates no helper")
    encoding = invoke(exe, "--encoding")
    assert base64.b64decode(encoding["encoded"]).decode("utf-16-le") == encoding["script"]
    report["checks"].append("UTF-16LE encoded command preserves Chinese")
    failure = invoke(exe, "--fail-helper", expected=3)
    assert failure["process"]["failedAsRequested"] and failure["elapsedMs"] < 2000, failure
    report["checks"].append("helper creation failure exits without a blocking dialog")
    report["warnings"].append(verify_warning(exe, "--network", overwrite=exe))
    report["warnings"].append(verify_warning(exe, "--unknown", expected=2, manual=True))

    unc = local_unc(exe)
    if os.path.isfile(unc):
        report["warnings"].append(verify_warning(unc, "--guard", cwd=local_unc(work), overwrite=exe, manual=True))
        # The local-looking symbolic link must resolve to a network executable.
        link = work / "network_link.exe"
        try:
            os.symlink(unc, link)
        except OSError as error:
            report["skipped"].append(f"network symlink: {error}")
        else:
            inspect("local symlink to network executable", link, 1)
            link.unlink()

        # A temporary per-user drive mapping is removed in finally; no server share
        # or persistent connection is created by this test.
        mpr = c.WinDLL("mpr", use_last_error=True)

        class NETRESOURCE(c.Structure):
            _fields_ = [("scope", w.DWORD), ("type", w.DWORD), ("display", w.DWORD),
                        ("usage", w.DWORD), ("local", w.LPWSTR), ("remote", w.LPWSTR),
                        ("comment", w.LPWSTR), ("provider", w.LPWSTR)]

        mpr.WNetAddConnection2W.argtypes = [c.POINTER(NETRESOURCE), w.LPCWSTR, w.LPCWSTR, w.DWORD]
        mpr.WNetCancelConnection2W.argtypes = [w.LPCWSTR, w.DWORD, w.BOOL]
        unused = next((letter + ":" for letter in "ZYXWVUTSRQPON" if KERNEL.GetDriveTypeW(letter + ":\\") == 1), None)
        if unused:
            remote = "\\\\localhost\\" + exe.drive[0] + "$"
            resource = NETRESOURCE(0, 1, 0, 0, unused, remote, None, None)
            code = mpr.WNetAddConnection2W(c.byref(resource), None, None, 0)
            if code == 0:
                try:
                    mapped = unused + str(exe)[2:]
                    inspect("mapped network drive", mapped, 1)
                    report["warnings"].append(verify_warning(mapped, "--guard", overwrite=exe, manual=True))
                finally:
                    assert mpr.WNetCancelConnection2W(unused, 0, True) == 0
            else:
                report["skipped"].append(f"drive mapping failed: {code}")
        else:
            report["skipped"].append("no unused drive letter")

        if args.release:
            # Stop during option parsing, before normal GUI/update work. Reaching
            # the release-only option error proves the startup guard allowed a
            # local executable despite a network cwd and network project argument.
            local = subprocess.run([str(args.release.resolve()), "--prefab-root", local_unc(work), "--shot"],
                                   cwd=local_unc(work), capture_output=True, timeout=8)
            assert local.returncode == 2 and b"GUI" in local.stderr, (local.returncode, local.stderr)
            report["checks"].append("local release allows network cwd/project argument")
            release_copy = work / "release_copy.exe"
            shutil.copy2(args.release, release_copy)
            started = time.monotonic()
            proc = subprocess.Popen([local_unc(release_copy)], cwd=local_unc(work))
            try:
                assert proc.wait(timeout=5) == 1
                elapsed = time.monotonic() - started
                hwnd, pid = wait_window()
                helper_handle = KERNEL.OpenProcess(0x100000 | 0x1000 | 0x1, False, pid)
                assert helper_handle
                try:
                    shutil.copyfile(args.release, release_copy)
                    assert USER.IsWindow(hwnd), "Release warning closed before overwrite"
                    assert USER.PostMessageW(hwnd, 0x10, 0, 0)
                    assert KERNEL.WaitForSingleObject(helper_handle, 5000) == 0
                finally:
                    if KERNEL.WaitForSingleObject(helper_handle, 0) == 258:
                        KERNEL.TerminateProcess(helper_handle, 99)
                    KERNEL.CloseHandle(helper_handle)
                report["release"] = {"exitCode": 1, "parentMs": round(elapsed * 1000), "overwriteWhileVisible": True}
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()
    else:
        report["skipped"].append("localhost administrative share inaccessible: real UNC/mapped/symlink/release checks")
    output = work / "report.json"
    output.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps(report, ensure_ascii=False, indent=2))
    print(f"Report: {output}")


if __name__ == "__main__":
    main()
