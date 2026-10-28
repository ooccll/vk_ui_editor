"""Incremental selection against local disposable SVN repositories and cache fixtures."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
EXE = ROOT / 'gui_imgui/build/texture_changes_driver.exe'
SVN = shutil.which('svn')
ADMIN = Path(SVN).with_name('svnadmin.exe')


def command(*args, env=None):
    if str(args[0]) == str(SVN):
        args = [str(a) + '@' if isinstance(a, Path) and '@' in str(a) else a for a in args]
    result = subprocess.run(list(map(str, args)), capture_output=True, env=env,
                            creationflags=subprocess.CREATE_NO_WINDOW, timeout=60)
    assert result.returncode == 0, (args, result.stdout, result.stderr)
    return result.stdout.decode('utf-8', errors='replace')


def group(png):
    return [png, png.with_suffix('.ktx'), Path(str(png) + '.meta'), png.with_suffix('.ktx.meta')]


def main():
    with tempfile.TemporaryDirectory(prefix='texture SVN 中文 ') as temporary:
        base = Path(temporary)
        repo, game = base / 'repo', base / 'game'
        command(ADMIN, 'create', repo)
        command(SVN, 'checkout', repo.as_uri(), game)
        project = game / 'tools/CocosCreator/project'
        project.mkdir(parents=True)
        folder = game / 'client/mui/Texture/中文目录'
        folder.mkdir(parents=True)
        original = folder / '图片@1.png'
        for file in group(original):
            file.write_bytes(b'base')
        (folder / 'Child').mkdir()
        (folder / 'Child/child.png').write_bytes(b'child')
        command(SVN, 'add', game, '--force')
        command(SVN, 'commit', game, '-m', 'fixture')
        env = dict(os.environ, LOCALAPPDATA=str(base / 'cache'))

        def scan(**kw):
            request = dict(project=str(project), directory=str(folder), **kw)
            file = base / 'request.json'
            file.write_text(json.dumps(request, ensure_ascii=False), encoding='utf-8')
            return json.loads(command(EXE, file, env=env))

        def expect(names, mode='svn'):
            result = scan()
            assert result['ok'] and result['mode'] == mode, result
            assert {Path(p).name for p in result['files']} == set(names), result
            return result

        before = {str(p): (p.read_bytes(), p.stat().st_mtime_ns) for p in group(original)}
        expect([])
        assert before == {str(p): (p.read_bytes(), p.stat().st_mtime_ns) for p in group(original)}
        for file in group(original):
            file.write_bytes(b'changed')
            expect([original.name])
            scan(op='record', png=str(original))
            expect([original.name])  # SVN remains authoritative over matching cache.
            command(SVN, 'revert', file)
        group(original)[1].unlink()
        expect([original.name])
        command(SVN, 'revert', group(original)[1])
        command(SVN, 'propset', 'custom', 'changed', original)
        expect([original.name])
        command(SVN, 'revert', original)
        added = folder / '新增.png'
        added.write_bytes(b'new')
        expect([added.name])
        command(SVN, 'add', added)
        expect([added.name])
        for file in group(added)[1:]:
            file.write_bytes(b'product')
        command(SVN, 'add', folder, '--force')
        command(SVN, 'commit', game, '-m', 'added')
        expect([])
        command(SVN, 'delete', original)
        original.write_bytes(b'restored but scheduled delete')
        result = expect([])
        assert result['errors'], result
        command(SVN, 'revert', original)
        original.write_bytes(b'base')
        ktx = group(original)[1]
        ktx.unlink()
        ktx.mkdir()
        assert expect([])['errors']
        ktx.rmdir()
        command(SVN, 'revert', ktx)
        # Text conflict in a related product; leave PNG present.
        other = base / 'other'
        command(SVN, 'checkout', repo.as_uri(), other)
        other_ktx = other / ktx.relative_to(game)
        other_ktx.write_bytes(b'remote change\n')
        command(SVN, 'commit', other_ktx, '-m', 'conflict fixture')
        ktx.write_bytes(b'local change\n')
        command(SVN, 'update', ktx, '--accept', 'postpone')
        assert expect([])['errors']
        command(SVN, 'revert', ktx)
        expect([])
        command(SVN, 'propset', 'svn:ignore', '*.ignored.png', folder)
        ignored = folder / 'new.ignored.png'
        ignored.write_bytes(b'ignored image')
        expect([ignored.name])
        assert scan(cancel=True)['cancelled']
        print('PASS clean/modified/added/unversioned/ignored/missing/conflict/blocked/deleted/cancel/nonrecursive SVN selection')

        # Outside a working copy: cache survives independent driver invocations.
        folder = base / 'fallback/client/mui/Texture/Test'
        project = base / 'fallback/tools/CocosCreator/project'
        folder.mkdir(parents=True)
        project.mkdir(parents=True)
        original = folder / 'cache.png'
        for file in group(original):
            file.write_bytes(b'cache fixture')
        assert expect([original.name], 'records')['warnings']
        scan(op='record', png=str(original))
        expect([], 'records')
        stat = original.stat()
        original.write_bytes(b'cache changed')
        os.utime(original, ns=(stat.st_atime_ns, stat.st_mtime_ns))
        expect([original.name], 'records')
        scan(op='record', png=str(original))
        group(original)[3].unlink()
        expect([original.name], 'records')
        group(original)[3].write_bytes(b'cache fixture')
        scan(op='record', png=str(original), corrupt=True)
        expect([original.name], 'records')
        print('PASS fallback persistence/content hashes/missing products/corrupt records')


if __name__ == '__main__':
    main()
