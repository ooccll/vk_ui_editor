"""Publish checked Windows release assets; never upload the source checkout."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PUBLIC_REPO = 'ooccll/vk-ui-editor-releases'
SOURCE_REPO = 'ooccll/prefab_preview_c-'
BASE_URL = 'https://github.com/' + PUBLIC_REPO
LEGACY_COMMIT = '8c469569f7a22e74c31c6828a65a16872d397187'
VERSION_FILE = 'gui_imgui/app_version.h'
MAX_ASSET = 256 * 1024 * 1024
MAX_NOTES = 128 * 1024
MAX_MANIFEST = 1024 * 1024


def run(*args, cwd=ROOT):
    result = subprocess.run(list(map(str, args)), cwd=cwd, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, encoding='utf-8', errors='replace',
                            env=dict(os.environ, PYTHONIOENCODING='utf-8', PYTHONUTF8='1'))
    if result.returncode:
        raise RuntimeError(f'{args[0]} 执行失败：{result.stderr.strip() or result.stdout.strip()}')
    return result.stdout.strip()


def version_tuple(text):
    if not re.fullmatch(r'(0|[1-9]\d{0,4})\.(0|[1-9]\d{0,4})\.(0|[1-9]\d{0,4})', text):
        raise ValueError('版本号必须为三段数字，例如 1.0.2')
    value = tuple(map(int, text.split('.')))
    if max(value) > 65535:
        raise ValueError('版本号分段不能超过 65535')
    return value


def change_notes(baseline, head='HEAD', cwd=ROOT):
    if not re.fullmatch('[0-9a-f]{40}', baseline):
        raise ValueError('上次发布的 sourceCommit 无效')
    run('git', 'merge-base', '--is-ancestor', baseline, head, cwd=cwd)
    records = run('git', 'log', '--no-merges', '--reverse', '--format=%H%x09%s',
                  f'{baseline}..{head}', cwd=cwd)
    lines = []
    for record in records.splitlines():
        commit, title = record.split('\t', 1)
        if re.fullmatch(r'发布版本 v\d+\.\d+\.\d+', title):
            changed = run('git', 'diff-tree', '--no-commit-id', '--name-only', '-r', commit, cwd=cwd)
            if changed.splitlines() == [VERSION_FILE]:
                continue
        lines.append('- ' + title)
    if not lines:
        raise ValueError('上次发布之后没有可发布的新提交')
    return '\n'.join(lines)


def normalize_history(history, version, notes):
    latest = version_tuple(version)
    if not isinstance(history, list):
        raise ValueError('历史更新说明必须为数组')
    if not isinstance(notes, str) or not notes.strip():
        raise ValueError('更新说明为空或格式无效')
    entries = {}
    for item in history:
        if not isinstance(item, dict) or not isinstance(item.get('version'), str) or not isinstance(item.get('notes'), str):
            raise ValueError('历史更新说明格式无效')
        number = version_tuple(item['version'])
        if not (1, 0, 1) <= number < latest or not item['notes'].strip():
            raise ValueError('历史版本超出范围或说明为空')
        if item['version'] in entries and entries[item['version']] != item['notes']:
            raise ValueError('同一历史版本存在冲突说明：' + item['version'])
        entries[item['version']] = item['notes']
    result = [dict(version=v, notes=entries[v]) for v in sorted(entries, key=version_tuple, reverse=True)]
    combined = '\n\n'.join('v' + item['version'] + '\n' + item['notes'] for item in [dict(version=version, notes=notes)] + result)
    if len(combined.encode('utf-8')) > MAX_NOTES:
        raise ValueError('累计更新说明超过 128 KiB，不能截断发布')
    return result


def manifest_text(manifest):
    text = json.dumps(manifest, ensure_ascii=False, indent=2)
    if len(text.encode('utf-8')) > MAX_MANIFEST:
        raise ValueError('更新清单超过 1 MiB，不能发布')
    return text


def manifest_metadata(version, source, size, sha256, notes, history):
    version_tuple(version)
    if not re.fullmatch('[0-9a-f]{40}', source):
        raise ValueError('源码提交无效')
    if not 0 < size <= MAX_ASSET or not re.fullmatch('[0-9a-f]{64}', sha256):
        raise ValueError('发布文件大小或校验信息无效')
    result = dict(schemaVersion=1, version=version, sourceCommit=source,
                size=size, sha256=sha256, history=normalize_history(history, version, notes),
                notes=notes, downloadUrl=f'{BASE_URL}/releases/download/v{version}/vk_ui_editor.exe',
                releaseUrl=f'{BASE_URL}/releases/tag/v{version}')
    manifest_text(result)
    return result


def make_manifest(version, source, exe, notes, history=None):
    return manifest_metadata(version, source, exe.stat().st_size,
                             hashlib.sha256(exe.read_bytes()).hexdigest(), notes, [] if history is None else history)


def validate_history_manifest(manifest, tag):
    if not isinstance(tag, str) or not tag.startswith('v'):
        raise ValueError('历史版本标签无效')
    version_tuple(tag[1:])
    if (not isinstance(manifest, dict) or type(manifest.get('schemaVersion')) is not int or
            manifest['schemaVersion'] != 1 or manifest.get('version') != tag[1:]):
        raise ValueError('历史更新清单与版本不匹配：' + tag)
    notes = manifest.get('notes')
    if not isinstance(notes, str) or not notes.strip() or len(notes.encode('utf-8')) > MAX_NOTES:
        raise ValueError('历史更新说明无效：' + tag)
    return manifest


def read_public_manifest(tag, work):
    # Each release has its own directory; never overwrite an existing asset.
    if not isinstance(tag, str) or not tag.startswith('v'):
        raise ValueError('历史版本标签无效')
    version_tuple(tag[1:])
    directory = work / 'history' / tag
    directory.mkdir(parents=True)
    run('gh', 'release', 'download', tag, '--repo', PUBLIC_REPO,
        '--pattern', 'update.json', '--dir', directory)
    path = directory / 'update.json'
    if path.stat().st_size > MAX_MANIFEST:
        raise ValueError('历史更新清单超过 1 MiB：' + tag)
    return validate_history_manifest(json.loads(path.read_text(encoding='utf-8')), tag)


def collect_history(previous, releases, load_manifest):
    if previous is None:
        return [] # v1.0.0 had no automatic updater or manifest.
    latest_tag = 'v' + previous['version']
    validate_history_manifest(previous, latest_tag)
    if 'history' in previous:
        history = normalize_history(previous['history'], previous['version'], previous['notes'])
    else:
        history = []
        seen = set()
        latest_number = version_tuple(previous['version'])
        for release in releases:
            if release.get('draft') or release.get('prerelease'):
                continue
            tag = release.get('tag_name', '')
            if not tag.startswith('v'):
                continue
            try:
                number = version_tuple(tag[1:])
            except ValueError:
                continue
            if not (1, 0, 1) <= number < latest_number or tag in seen:
                continue
            seen.add(tag)
            manifest = validate_history_manifest(load_manifest(tag), tag)
            history.append(dict(version=manifest['version'], notes=manifest['notes']))
        history = normalize_history(history, previous['version'], previous['notes'])
    return [dict(version=previous['version'], notes=previous['notes'])] + history


def resolve_notes(automatic, notes_file=None):
    notes = notes_file.read_text(encoding='utf-8-sig').strip() if notes_file else automatic
    if not notes:
        raise ValueError('指定的更新说明为空')
    if len(notes.encode('utf-8')) > MAX_NOTES:
        raise ValueError('更新说明超过 128 KiB')
    return notes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--version', required=True)
    parser.add_argument('--notes-file', type=Path)
    args = parser.parse_args()
    version = args.version
    version_tuple(version)
    tag = 'v' + version
    if run('git', 'status', '--porcelain'):
        raise RuntimeError('工作区不干净，请先提交并推送改动后发布')
    branch = run('git', 'symbolic-ref', '--short', 'HEAD')
    upstream = run('git', 'rev-parse', '--abbrev-ref', '@{upstream}')
    if upstream != 'origin/' + branch:
        raise RuntimeError('当前分支必须跟踪 origin 上的同名分支')
    source_repo = json.loads(run('gh', 'repo', 'view', '--json', 'nameWithOwner,visibility'))
    if source_repo != dict(nameWithOwner=SOURCE_REPO, visibility='PRIVATE'):
        raise RuntimeError('源码仓库身份或私有状态不符合发布配置')
    public = json.loads(run('gh', 'api', 'repos/' + PUBLIC_REPO))
    if public['private'] or not public['permissions'].get('push'):
        raise RuntimeError('公开发布仓库不可写或不是公开仓库')
    latest = json.loads(run('gh', 'api', 'repos/' + PUBLIC_REPO + '/releases/latest'))
    if not latest['tag_name'].startswith('v') or version_tuple(version) <= version_tuple(latest['tag_name'][1:]):
        raise RuntimeError('新版本必须高于当前 Latest 版本')
    # Listing tags also rejects a version which has a tag but no release.
    existing_tags = run('gh', 'api', '--paginate', f'repos/{PUBLIC_REPO}/git/matching-refs/tags/v', '--jq', '.[].ref')
    if 'refs/tags/' + tag in existing_tags.splitlines():
        raise RuntimeError('版本标签已经存在，禁止覆盖')
    catalog = run('gh', 'api', '--paginate', f'repos/{PUBLIC_REPO}/releases', '--jq',
                  '.[] | {tag_name, draft, prerelease}')
    releases = [json.loads(line) for line in catalog.splitlines() if line.strip()]
    if any(release['tag_name'] == tag for release in releases):
        raise RuntimeError('版本或草稿已存在，请先检查已有草稿，不会覆盖')
    run('git', 'push', '--dry-run', 'origin', branch)
    work = Path(tempfile.mkdtemp(prefix='vk-editor-publish-'))
    print('发布产物目录：', work, flush=True)
    asset_names = [asset['name'] for asset in latest['assets']]
    previous = None
    if 'update.json' in asset_names:
        previous = read_public_manifest(latest['tag_name'], work)
        baseline = previous['sourceCommit']
    elif latest['tag_name'] == 'v1.0.0':
        baseline = LEGACY_COMMIT
    else:
        raise RuntimeError('上次发布缺少 update.json，无法确定提交范围')
    source_head = run('git', 'rev-parse', 'HEAD')
    notes = change_notes(baseline, source_head)
    notes = resolve_notes(notes, args.notes_file)
    history = collect_history(previous, releases, lambda tag: read_public_manifest(tag, work))
    # Preflight every note and the complete serialized payload before changing
    # the version header or building. Final hashes/commit IDs have fixed lengths.
    manifest_metadata(version, source_head, MAX_ASSET, '0' * 64, notes, history)
    header = ROOT / VERSION_FILE
    original = header.read_bytes()
    parts = version_tuple(version)
    content = ('#pragma once\n#define VK_EDITOR_VERSION "' + version + '"\n' +
               '#define VK_EDITOR_VERSION_RESOURCE ' + ','.join(map(str, (*parts, 0))) + '\n')
    if original.decode('utf-8').replace('\r\n','\n') == content:
        raise RuntimeError('版本头文件已是目标版本，请使用新的版本号')
    header.write_text(content, encoding='utf-8', newline='\n')
    committed = False
    try:
        # Only terminate the executable which locks our default build output.
        exe = ROOT / 'gui_imgui/build/vk_ui_editor.exe'
        os.environ['VK_EDITOR_BUILD_TARGET'] = str(exe)
        run('powershell.exe', '-NoProfile', '-Command',
            "Get-CimInstance Win32_Process -Filter \"Name='vk_ui_editor.exe'\" | "
            "Where-Object { $_.ExecutablePath -eq $env:VK_EDITOR_BUILD_TARGET } | "
            "ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction Stop }")
        print(run('bash', 'tools/build_gui_imgui.sh', 'release'), flush=True)
        print(run(sys.executable, 'tests/app_update.py', '--release', exe), flush=True)
        print(run(sys.executable, 'tests/publish_release.py'), flush=True)
        if run('git', 'rev-parse', 'HEAD') != source_head:
            raise RuntimeError('构建期间源码 HEAD 已变化，已停止发布')
        if run('git', 'status', '--porcelain', '--untracked-files=all', '--', '.', ':!'+VERSION_FILE):
            raise RuntimeError('构建或验证产生了额外源码变更，已停止发布')
        run('git', 'add', '--', VERSION_FILE)
        run('git', 'commit', '-m', '发布版本 ' + tag)
        committed = True
        run('git', 'push', 'origin', branch)
    except Exception:
        if not committed:
            header.write_bytes(original)
            run('git', 'reset', '--', VERSION_FILE)
        raise
    source = run('git', 'rev-parse', 'HEAD')
    # Freeze the exact built file before upload.
    import shutil
    asset = work / 'vk_ui_editor.exe'
    shutil.copyfile(exe, asset)
    manifest = make_manifest(version, source, asset, notes, history)
    (work / 'update.json').write_text(manifest_text(manifest),encoding='utf-8')
    (work / 'SHA256SUMS.txt').write_text(manifest['sha256']+'  vk_ui_editor.exe\n',encoding='ascii')
    notes_path = work / 'release-notes.md'
    notes_path.write_text(notes+'\n\n下载 vk_ui_editor.exe 到本机运行。支持菜单内检查和安装更新。\n',encoding='utf-8')
    assets = [asset,work/'update.json',work/'SHA256SUMS.txt']
    run('gh','release','create',tag,*assets,'--repo',PUBLIC_REPO,'--title','剑网三界面辅助工具 '+tag,
        '--notes-file',notes_path,'--draft')
    try:
        check = work / 'download-check'; check.mkdir()
        run('gh','release','download',tag,'--repo',PUBLIC_REPO,'--dir',check)
        for path in assets:
            if path.read_bytes() != (check/path.name).read_bytes():
                raise RuntimeError('回下载校验失败：'+path.name)
        # A concurrently published version must not be silently superseded.
        current = json.loads(run('gh','api',f'repos/{PUBLIC_REPO}/releases/latest'))
        if current['id'] != latest['id']:
            raise RuntimeError('发布期间 Latest 已被其他人更新，请检查草稿')
        run('gh','release','edit',tag,'--repo',PUBLIC_REPO,'--draft=false','--latest')
        published = json.loads(run('gh','release','view',tag,'--repo',PUBLIC_REPO,'--json','isDraft,url'))
        if published['isDraft']:
            raise RuntimeError('发布状态验证失败')
        print('已发布：'+published['url'])
    except Exception:
        print('发布未完成，保留 Release 及本地产物，请检查状态：'+BASE_URL+'/releases',file=sys.stderr)
        raise


if __name__ == '__main__':
    # PowerShell pipes otherwise select the legacy GBK locale for Python output.
    # Child Python tests also use UTF-8 so their Chinese paths survive capture.
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')
    sys.stderr.reconfigure(encoding='utf-8', errors='replace')
    try:
        main()
    except Exception as error:
        print('发布失败：'+str(error),file=sys.stderr)
        sys.exit(1)
