"""Offline release-note range and artifact tests using a disposable Git repository."""
import importlib.util
import json
from pathlib import Path
import subprocess
import tempfile
from unittest import mock

ROOT=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('publish',ROOT/'tools/publish_github_release.py')
publish=importlib.util.module_from_spec(spec);spec.loader.exec_module(publish)


def history_tests(repo, exe, source):
    previous=dict(schemaVersion=1,version='1.0.10',sourceCommit=source,notes='- 第十版说明')
    descriptions={'v1.0.1':'- 初始更新', 'v1.0.9':'人工说明\n  保留缩进和中文\n'}
    releases=[dict(tag_name=tag,draft=draft,prerelease=pre) for tag,draft,pre in (
        ('v1.0.0',False,False),('v1.0.1',False,False),('v1.0.9',False,False),
        ('v1.0.10',False,False),('v1.0.9',False,False),('v1.1.0',False,False),
        ('v1.0.2',True,False),('v1.0.3',False,True),('vnext',False,False))]
    loaded=[]
    def load(tag):
        loaded.append(tag)
        return dict(schemaVersion=1,version=tag[1:],notes=descriptions[tag])
    history=publish.collect_history(previous,releases,load)
    assert loaded==['v1.0.1','v1.0.9']
    assert [entry['version'] for entry in history]==['1.0.10','1.0.9','1.0.1']
    assert history[1]['notes']==descriptions['v1.0.9']
    manifest=publish.make_manifest('1.1.0',source,exe,'- 当前版说明',history)
    assert manifest['notes']=='- 当前版说明' and manifest['schemaVersion']==1
    assert manifest['history']==history
    assert len(publish.manifest_text(manifest).encode('utf-8'))<=publish.MAX_MANIFEST
    inherited=publish.collect_history(manifest,releases,lambda tag: (_ for _ in ()).throw(AssertionError('unexpected fetch')))
    assert inherited==[dict(version='1.1.0',notes='- 当前版说明')]+history
    assert publish.collect_history(None,releases,load)==[]
    assert publish.normalize_history(history+[history[-1]],'1.1.0','- 新版')==history
    invalid=[None,{},[None],[dict(version='1.1.0',notes='same')],[dict(version='2.0.0',notes='future')],
             [dict(version='1.0.0',notes='legacy')],[dict(version='1.00.1',notes='bad')],
             [dict(version='1.0.1',notes=' ')],[dict(version='1.0.1',notes=5)],
             history+[dict(version='1.0.1',notes='冲突说明')],
             [dict(version='1.0.1',notes='中'*(publish.MAX_NOTES//3))]]
    for value in invalid:
        try:publish.normalize_history(value,'1.1.0','目标版');raise AssertionError('invalid history accepted')
        except ValueError:pass
    try:publish.collect_history({**previous,'history':'broken'},releases,load);raise AssertionError('corrupt inherited history accepted')
    except ValueError:pass
    try:publish.collect_history(previous,releases,lambda tag: dict(schemaVersion=1,version='9.0.0',notes='mismatch'));raise AssertionError('mismatched release accepted')
    except ValueError:pass
    for invalid_manifest in ([],{**previous,'schemaVersion':True},{**previous,'notes':None}):
        try:publish.validate_history_manifest(invalid_manifest,'v1.0.10');raise AssertionError('malformed historical manifest accepted')
        except ValueError:pass
    try:publish.read_public_manifest('/1.0.10',repo);raise AssertionError('invalid tag accepted')
    except ValueError:pass
    try:publish.manifest_text(dict(notes='x'*publish.MAX_MANIFEST));raise AssertionError('oversized manifest accepted')
    except ValueError:pass

    # A historical download failure must stop the real entrypoint before the
    # version header, build, commits or uploads can be changed.
    header=repo/publish.VERSION_FILE
    original=header.read_bytes()
    work=repo/'preflight';work.mkdir()
    def command(*args,**kwargs):
        if args==('git','status','--porcelain'):return ''
        if args==('git','symbolic-ref','--short','HEAD'):return 'main'
        if args==('git','rev-parse','--abbrev-ref','@{upstream}'):return 'origin/main'
        if args==('git','rev-parse','HEAD'):return source
        if args==('git','push','--dry-run','origin','main'):return ''
        if args[:3]==('gh','repo','view'):return json.dumps(dict(nameWithOwner=publish.SOURCE_REPO,visibility='PRIVATE'))
        if args==('gh','api','repos/'+publish.PUBLIC_REPO):return json.dumps(dict(private=False,permissions=dict(push=True)))
        if args==('gh','api','repos/'+publish.PUBLIC_REPO+'/releases/latest'):
            return json.dumps(dict(tag_name='v1.0.10',assets=[dict(name='update.json')]))
        if 'git/matching-refs' in ' '.join(args):return ''
        if args[:3]==('gh','api','--paginate'):return '\n'.join(json.dumps(r) for r in releases if r['tag_name']!='v1.1.0')
        raise AssertionError(('unexpected mutation or command',args))
    def download(tag,work):
        if tag=='v1.0.10':return previous
        raise RuntimeError('历史附件下载失败')
    with mock.patch.object(publish,'ROOT',repo), mock.patch.object(publish,'run',side_effect=command), \
         mock.patch.object(publish,'read_public_manifest',side_effect=download), \
         mock.patch.object(publish,'change_notes',return_value='新版本说明'), \
         mock.patch.object(publish.tempfile,'mkdtemp',return_value=str(work)), \
         mock.patch.object(publish.sys,'argv',['publish','--version','1.1.0']):
        try:publish.main();raise AssertionError('failed history fetch did not abort')
        except RuntimeError as error:assert '历史附件下载失败' in str(error)
    assert header.read_bytes()==original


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
        # The schema-1 fields consumed by old clients retain their exact meaning.
        assert m['schemaVersion']==1 and m['notes']==expected and m['history']==[]
        notes_file=repo/'更新说明.md';notes_file.write_text('人工整理的说明',encoding='utf-8-sig')
        assert publish.resolve_notes(expected,notes_file)=='人工整理的说明'
        assert publish.resolve_notes(expected)==expected
        notes_file.write_text(' ',encoding='utf-8')
        try:publish.resolve_notes(expected,notes_file);raise AssertionError('empty override accepted')
        except ValueError:pass
        for invalid in ('v1.0.0','1.0','1.01.0','65536.0.0'):
            try:publish.version_tuple(invalid);raise AssertionError(invalid)
            except ValueError:pass
        history_tests(repo,fake,git('rev-parse','HEAD'))
    print('PASS release ranges, version-only exclusion, no duplicates, missing/empty baselines and manifest')
    print('PASS history bootstrap/inheritance, numeric order, exact notes, exclusions, conflicts, limits and preflight failure')


if __name__=='__main__':main()
