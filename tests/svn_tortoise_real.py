"""Open and CANCEL a real TortoiseSVN commit dialog against an isolated local repository.

Uses launch() from the native driver, never SVN Add/commit on the user's working copy.
Requires Windows desktop access and the installed TortoiseSVN GUI.
"""
import ctypes
from ctypes import wintypes as W
import json
from pathlib import Path
import subprocess
import tempfile
import time

from svn_commit_test import ROOT, EXE, SVN, ADMIN, command, write

user = ctypes.WinDLL('user32', use_last_error=True)
kernel = ctypes.WinDLL('kernel32', use_last_error=True)
callback = ctypes.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
user.EnumWindows.argtypes = [callback, W.LPARAM]
user.EnumChildWindows.argtypes = [W.HWND, callback, W.LPARAM]
user.GetWindowThreadProcessId.argtypes = [W.HWND, ctypes.POINTER(W.DWORD)]
user.GetClassNameW.argtypes = [W.HWND, W.LPWSTR, ctypes.c_int]
user.IsWindowVisible.argtypes = [W.HWND]
user.PostMessageW.argtypes = [W.HWND, W.UINT, W.WPARAM, W.LPARAM]
user.SendMessageTimeoutW.argtypes = [W.HWND, W.UINT, W.WPARAM, W.LPARAM, W.UINT, W.UINT, ctypes.POINTER(ctypes.c_size_t)]
user.SendMessageTimeoutW.restype = W.LPARAM
kernel.CreateToolhelp32Snapshot.argtypes = [W.DWORD, W.DWORD]
kernel.CreateToolhelp32Snapshot.restype = W.HANDLE
kernel.CloseHandle.argtypes = [W.HANDLE]
kernel.OpenProcess.argtypes = [W.DWORD, W.BOOL, W.DWORD]
kernel.OpenProcess.restype = W.HANDLE
kernel.VirtualAllocEx.argtypes = [W.HANDLE, ctypes.c_void_p, ctypes.c_size_t, W.DWORD, W.DWORD]
kernel.VirtualAllocEx.restype = ctypes.c_void_p
kernel.VirtualFreeEx.argtypes = [W.HANDLE, ctypes.c_void_p, ctypes.c_size_t, W.DWORD]
kernel.WriteProcessMemory.argtypes = [W.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p]
kernel.ReadProcessMemory.argtypes = [W.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p]


class ProcessEntry(ctypes.Structure):
    _fields_ = [('dwSize', W.DWORD), ('cntUsage', W.DWORD), ('pid', W.DWORD),
                ('heap', ctypes.c_size_t), ('module', W.DWORD), ('threads', W.DWORD),
                ('parent', W.DWORD), ('priority', W.LONG), ('flags', W.DWORD), ('exe', W.WCHAR * 260)]


kernel.Process32FirstW.argtypes = [W.HANDLE, ctypes.POINTER(ProcessEntry)]
kernel.Process32NextW.argtypes = [W.HANDLE, ctypes.POINTER(ProcessEntry)]


def children(parent):
    snapshot = kernel.CreateToolhelp32Snapshot(2, 0)
    try:
        entry = ProcessEntry(); entry.dwSize = ctypes.sizeof(entry)
        more = kernel.Process32FirstW(snapshot, ctypes.byref(entry)); found = []
        while more:
            if entry.parent == parent and entry.exe.lower() == 'tortoiseproc.exe': found.append(entry.pid)
            more = kernel.Process32NextW(snapshot, ctypes.byref(entry))
        return found
    finally:
        kernel.CloseHandle(snapshot)


def windows(pids):
    result = []
    @callback
    def visit(hwnd, unused):
        pid = W.DWORD(); user.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value in pids and user.IsWindowVisible(hwnd): result.append(hwnd)
        return True
    user.EnumWindows(visit, 0)
    return result


def send(hwnd, msg, wp=0, lp=0):
    result = ctypes.c_size_t()
    if not user.SendMessageTimeoutW(hwnd, msg, wp, lp, 2, 1000, ctypes.byref(result)):
        return 0
    return result.value


def controls(window):
    result = []
    @callback
    def visit(hwnd, unused):
        cls = ctypes.create_unicode_buffer(256); user.GetClassNameW(hwnd, cls, 256)
        text = ctypes.create_unicode_buffer(16384)
        send(hwnd, 0x000D, len(text), ctypes.cast(text, ctypes.c_void_p).value)
        result.append((hwnd, cls.value, text.value))
        return True
    user.EnumChildWindows(window, visit, 0)
    return result


class ListItem(ctypes.Structure):
    _fields_ = [('mask', W.UINT), ('item', ctypes.c_int), ('column', ctypes.c_int),
                ('state', W.UINT), ('state_mask', W.UINT), ('text', ctypes.c_void_p),
                ('text_size', ctypes.c_int), ('image', ctypes.c_int), ('param', W.LPARAM),
                ('indent', ctypes.c_int), ('group_id', ctypes.c_int), ('columns', W.UINT),
                ('column_indices', ctypes.c_void_p), ('column_formats', ctypes.c_void_p), ('group', ctypes.c_int)]


def first_row(list_window):
    # LVM_GETITEMTEXT uses a pointer in the target process; marshal a scratch
    # buffer explicitly. Only our own temporary test dialog is accessed.
    pid = W.DWORD(); user.GetWindowThreadProcessId(list_window, ctypes.byref(pid))
    process = kernel.OpenProcess(0x438, False, pid.value)
    assert process
    remote = kernel.VirtualAllocEx(process, None, 8192, 0x3000, 0x04)
    assert remote
    try:
        values = []
        for column in range(4):
            item = ListItem(); item.column = column; item.text = remote + ctypes.sizeof(item); item.text_size = 2048
            assert kernel.WriteProcessMemory(process, remote, ctypes.byref(item), ctypes.sizeof(item), None)
            send(list_window, 0x1073, 0, remote)
            text = ctypes.create_unicode_buffer(2048)
            assert kernel.ReadProcessMemory(process, item.text, text, ctypes.sizeof(text), None)
            values.append(text.value)
        return values
    finally:
        kernel.VirtualFreeEx(process, remote, 0, 0x8000); kernel.CloseHandle(process)


def main():
    tortoise = Path(SVN).with_name('TortoiseProc.exe')
    with tempfile.TemporaryDirectory(prefix='svn_real_') as temp:
        temp = Path(temp); repo = temp / 'repo'; wc = temp / '中文 工作副本'
        command(ADMIN, 'create', repo); command(SVN, 'checkout', repo.as_uri(), wc)
        prefab = write(wc / 'MainCity/MainCityPvp/WidgetEnemyPlayerCell.prefab', 'original')
        command(SVN, 'add', wc, '--force'); command(SVN, 'commit', wc, '-m', 'isolated UI baseline')
        write(prefab, 'modified')
        before_revision = command(SVN, 'info', '--show-item', 'revision', wc).strip()
        message = 'TSVN_QUOTE_TEST 中文提交说明'
        marker = temp / 'done'
        request = write(temp / 'request.json', {'commit_paths': [str(prefab)], 'message': message,
                        'tortoise': str(tortoise), 'launch_wait_marker': str(marker)})
        driver = subprocess.Popen([str(EXE), str(request)], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                  creationflags=subprocess.CREATE_NO_WINDOW)
        owned = set(); diagnostics = []
        try:
            until = time.monotonic() + 25; selected = None
            while time.monotonic() < until:
                owned.update(children(driver.pid))
                for window in windows(owned):
                    items = controls(window)
                    diagnostics = [(cls, text) for hwnd, cls, text in items if text]
                    lists = [hwnd for hwnd, cls, text in items if cls == 'SysListView32']
                    if any(message in text for hwnd, cls, text in items) and any(send(h, 0x1004) == 1 for h in lists):
                        selected = window; break
                if selected: break
                if driver.poll() is not None: break
                time.sleep(.15)
            assert selected, ('Tortoise commit dialog did not show the candidate and message', diagnostics)
            candidate_text = [text for h in lists if send(h, 0x1004) == 1 for text in first_row(h)]
            assert any('WidgetEnemyPlayerCell.prefab' in text for text in candidate_text), candidate_text
            # IDCANCEL only. Never send IDOK or click the Commit button.
            user.PostMessageW(selected, 0x0111, 2, 0)
            until = time.monotonic() + 10
            while windows(owned) and time.monotonic() < until: time.sleep(.1)
            assert not windows(owned), 'TortoiseSVN did not close after Cancel'
            write(marker, 'done')
            stdout, stderr = driver.communicate(timeout=10)
            result = json.loads(stdout.decode('utf-8'))
            assert driver.returncode == 0 and result['ok'], (result, stderr)
            assert command(SVN, 'info', '--show-item', 'revision', wc).strip() == before_revision
            assert command(SVN, 'status', prefab).startswith('M')
            write(ROOT / 'tests/out/svn_tortoise_real.json', {'candidate': candidate_text, 'message': message,
                  'cancelled': True, 'revision_unchanged': True})
            print('PASS real TortoiseSVN commit window: one candidate, exact UTF-8 message, Cancel; no commit performed')
        finally:
            for window in windows(owned): user.PostMessageW(window, 0x0111, 2, 0)
            if driver.poll() is None:
                write(marker, 'done')
                try: driver.communicate(timeout=5)
                except subprocess.TimeoutExpired: driver.kill(); driver.communicate()


if __name__ == '__main__':
    main()
