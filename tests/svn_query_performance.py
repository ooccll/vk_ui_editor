"""Compare identical local SVN queries; measure native process launches, not log display."""
import argparse
from collections import Counter
import ctypes
import json
import os
from pathlib import Path
import re
import statistics
import tempfile
import time

from svn_commit_test import ROOT, EXE, SVN, ADMIN, command, write


def build_baseline(exe, revision):
    root = ROOT / 'tests/out/svn_baseline'
    for name in ('gui_imgui/svn_commit.h', 'gui_imgui/svn_commit.cpp', 'gui_imgui/svn_collect.cpp', 'tests/svn_commit_driver.cpp'):
        content = command('git', '-C', ROOT, 'show', revision + ':' + name)
        if name == 'gui_imgui/svn_commit.cpp':
            content = '#include "tests/svn_metrics.h"\n' + content
            needle = 'process.h = pi.hProcess; thread.h = pi.hThread;'
            assert needle in content
            content = content.replace(needle, needle + '\n    svn_test::ProcessProbe probe(args);')
        elif name == 'tests/svn_commit_driver.cpp':
            content = '#include "tests/svn_metrics.h"\n' + content
            needle = 'LocalFree(argv); std::cout << result.dump()'
            assert needle in content
            content = content.replace(needle, 'result["metrics"] = svn_test::report();\n    ' + needle)
        write(root / name, content)
    command('zig', 'c++', '-target', 'x86_64-windows-gnu', '-std=c++17', '-O2', '-I' + str(root), '-I' + str(ROOT),
            root / 'tests/svn_commit_driver.cpp', root / 'gui_imgui/svn_collect.cpp', root / 'gui_imgui/svn_commit.cpp',
            '-lole32', '-lshell32', '-luser32', '-o', exe)


def progress_checks(result, count):
    samples = [(ms, int(m[1]), int(m[2])) for ms, text in result['progress']
               if (m := re.fullmatch(r'已检查 (\d+) / (\d+)', text))]
    assert samples[0][1:] == (0, count) and samples[-1][1:] == (count, count), samples
    assert all(s[2] == count for s in samples)
    assert all(a[1] < b[1] for a, b in zip(samples, samples[1:]))
    assert all(b[0] - a[0] >= 100 for a, b in zip(samples, samples[1:]) if b[1] != count)
    assert all('候选' not in line and '根预制' not in line and 'SVN Add：' not in line for line in result['log'])
    assert all(not any(token in text for token in ('\\', ':/')) for ms, text in result['progress'])


def assert_dead(directory):
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.OpenProcess.restype = ctypes.c_void_p
    kernel.GetExitCodeProcess.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_ulong)]
    kernel.CloseHandle.argtypes = [ctypes.c_void_p]
    for p in directory.glob('*.pid'):
        handle = kernel.OpenProcess(0x1000, False, int(p.stem))
        if handle:
            code = ctypes.c_ulong()
            assert kernel.GetExitCodeProcess(handle, ctypes.byref(code)) and code.value != 259, p
            kernel.CloseHandle(handle)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--baseline', type=Path, default=ROOT / 'tests/out/svn_commit_baseline.exe')
    parser.add_argument('--baseline-ref', default='97227c0')
    parser.add_argument('--repeats', type=int, default=3)
    args = parser.parse_args()
    if not args.baseline.exists(): build_baseline(args.baseline, args.baseline_ref)
    measurements = []
    with tempfile.TemporaryDirectory(prefix='svn_perf_') as temp:
        tmp = Path(temp)
        repo, wc = tmp / 'repo', tmp / 'wc'
        command(ADMIN, 'create', repo); command(SVN, 'checkout', repo.as_uri(), wc)
        files = [write(wc / f'{i:04}.txt', 'baseline') for i in range(1000)]
        command(SVN, 'add', wc, '--force'); command(SVN, 'commit', wc, '-m', 'isolated performance fixture')
        for i in range(0, 1000, 10): write(files[i], 'modified')

        def run(exe=EXE, **request):
            data = {'svn': SVN, 'prepare': True, **request}
            p = write(tmp / 'request.json', json.loads(json.dumps(data, default=str)))
            start = time.perf_counter(); result = json.loads(command(exe, p)); elapsed = time.perf_counter() - start
            assert result['metrics']['active'] == 0
            return result, elapsed

        # Duplicate inputs are queried only once, and info supplies both repository and URL.
        duplicate, _ = run(files=files[:20] + files[:20])
        assert duplicate['ok'] and duplicate['metrics']['calls'] == 22, duplicate
        counts = Counter(tuple(c) for c in duplicate['metrics']['commands'])
        assert max(counts.values()) == 1 and '--show-item' not in str(duplicate['metrics']['commands'])
        progress_checks(duplicate, 20)

        # New siblings share the preflight parent info; their own URLs are refreshed after Add.
        fresh = [write(wc / ('new-' + str(i) + '.txt')) for i in range(8)]
        added, _ = run(files=fresh)
        assert added['ok'], added
        parent_info = [c for c in added['metrics']['commands'] if c[0] == 'info' and c[-1] == str(wc) + '@']
        assert len(parent_info) == 1, parent_info
        for p in fresh:
            own_info = [c for c in added['metrics']['commands'] if c[0] == 'info' and c[-1] == str(p) + '@']
            assert len(own_info) == 2, own_info
            assert p.name in added['groups'][0]['message']

        # All eight in-flight readers must exit on cancellation or first real error.
        for mode in ('parallel-slow', 'parallel-fail'):
            folder = tmp / mode; folder.mkdir()
            paths = [tmp / ('000-fail.txt' if i == 0 else f'query-{i:03}.txt') for i in range(32)]
            os.environ['SVN_TEST_PROCESS_MODE'] = mode
            os.environ['SVN_TEST_PROCESS_DIRECTORY'] = str(folder)
            extra = {'cancel_marker': folder / 'ready', 'cancel_after_ms': 10} if mode == 'parallel-slow' else {}
            try:
                stopped, seconds = run(files=paths, svn=EXE, **extra)
            finally:
                os.environ.pop('SVN_TEST_PROCESS_MODE'); os.environ.pop('SVN_TEST_PROCESS_DIRECTORY')
            assert seconds < 4 and stopped['metrics']['calls'] == 8 and stopped['metrics']['peak'] == 8, (seconds, stopped)
            if mode == 'parallel-slow': assert stopped.get('cancelled'), stopped
            else: assert not stopped.get('cancelled') and 'intentional-query-failure' in stopped['error'], stopped
            assert_dead(folder)
        print('PASS query caching, cache refresh after Add, throttled progress and 8-way stop/failure cleanup', flush=True)

        for count in (100, 1000):
            before, after = [], []
            for repeat in range(args.repeats):
                baseline, old_seconds = run(args.baseline, files=files[:count])
                optimized, new_seconds = run(files=files[:count])
                assert baseline['ok'] and optimized['ok'] and baseline['groups'] == optimized['groups']
                assert baseline['metrics']['calls'] == count * 2 + count // 10 * 2
                assert optimized['metrics']['calls'] == count + count // 10
                assert 1 < optimized['metrics']['peak'] <= 8
                progress_checks(optimized, count)
                before.append(old_seconds); after.append(new_seconds)
                print(f'{count} paths run {repeat+1}: {old_seconds:.3f}s/{baseline["metrics"]["calls"]} calls -> '
                      f'{new_seconds:.3f}s/{optimized["metrics"]["calls"]} calls', flush=True)
            row = {'candidates': count, 'modified': count // 10, 'repeats': args.repeats,
                   'baseline_median_seconds': round(statistics.median(before), 3),
                   'optimized_median_seconds': round(statistics.median(after), 3),
                   'baseline_calls': baseline['metrics']['calls'], 'optimized_calls': optimized['metrics']['calls'],
                   'peak_processes': optimized['metrics']['peak']}
            measurements.append(row)
        output = ROOT / 'tests/out/svn_query_performance.json'
        write(output, measurements)
        print(json.dumps(measurements, ensure_ascii=False, indent=2), flush=True)


if __name__ == '__main__':
    main()
