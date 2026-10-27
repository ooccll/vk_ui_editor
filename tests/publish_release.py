"""Offline release-note range and artifact tests using a disposable Git repository."""
import importlib.util
import json
from pathlib import Path
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('publish',ROOT/'tools/publish_github_release.py')
publish=importlib.util.module_from_spec(spec);spec.loader.exec_module(publish)


def main():
    with tempfile.TemporaryDirectory(prefix='vk-release-tests-') as tmp:
        repo=Path(tmp)
        def git(*args):return publish.run('git',*args,cwd=repo)
        git('init');git('config','user.name','Release test');git('config','user.email','test@example.invalid')
        (repo/'file').write_text('base');git('add','.');git('commit','-m','初始版本')
        base=git('rev-parse','HEAD')
        (repo/'file').write_text('feature');git('commit','-am','新增更新菜单')
        (repo/'file').write_text('fix');git('commit','-am','修复下载失败')
        expected='- 新增更新菜单\n- 修复下载失败'
        assert publish.change_notes(base,cwd=repo)==expected
        header=repo/publish.VERSION_FILE;header.parent.mkdir();header.write_text('version')
        git('add','.');git('commit','-m','发布版本 v1.0.1')
        assert publish.change_notes(base,cwd=repo)==expected
        second=git('rev-parse','HEAD')
        try:publish.change_notes(second,cwd=repo);raise AssertionError('empty range accepted')
        except ValueError:pass
        (repo/'file').write_text('next');git('commit','-am','支持长更新说明')
        assert publish.change_notes(second,cwd=repo)=='- 支持长更新说明'
        try:publish.change_notes('0'*40,cwd=repo);raise AssertionError('unknown baseline accepted')
        except RuntimeError:pass
        fake=repo/'vk_ui_editor.exe';fake.write_bytes(b'fixture')
        m=publish.make_manifest('1.0.2',git('rev-parse','HEAD'),fake,expected)
        assert m['size']==7 and m['notes']==expected and '/v1.0.2/' in m['downloadUrl']
        assert json.loads(json.dumps(m))==m
        notes_file=repo/'更新说明.md';notes_file.write_text('人工整理的说明',encoding='utf-8-sig')
        assert publish.resolve_notes(expected,notes_file)=='人工整理的说明'
        assert publish.resolve_notes(expected)==expected
        notes_file.write_text(' ',encoding='utf-8')
        try:publish.resolve_notes(expected,notes_file);raise AssertionError('empty override accepted')
        except ValueError:pass
        for invalid in ('v1.0.0','1.0','1.01.0','65536.0.0'):
            try:publish.version_tuple(invalid);raise AssertionError(invalid)
            except ValueError:pass
    print('PASS release ranges, version-only exclusion, no duplicates, missing/empty baselines and manifest')


if __name__=='__main__':main()
