"""Update menu/notes/progress and unsaved exit with the real ImGui input driver."""
from pathlib import Path
import re
import gui_workspace_tabs as tabs

ROOT=Path(__file__).resolve().parents[1]
EXE=ROOT/'gui_imgui/build/vk_ui_editor_debug.exe'
tabs.OUT=ROOT/'tests/out/gui_app_update'
BASE='https://github.com/ooccll/vk-ui-editor-releases'
RELEASE=dict(schemaVersion=1,version='2.0.0',sourceCommit='1'*40,size=1000,sha256='1'*64,
             notes='\n'.join(f'- 更新说明第 {n} 条：支持运行中更新检查，并改善使用体验。' for n in range(1,45)),
             downloadUrl=BASE+'/releases/download/v2.0.0/vk_ui_editor.exe',releaseUrl=BASE+'/releases/tag/v2.0.0')


def state(frame=2,**kw):return dict(frame=frame,op='update-state',release=RELEASE,**kw)


def main():
    no=tabs.run(EXE,'no_update',[dict(frame=2,op='update-state')])
    assert 'menu-update' not in no['controls']
    visible=tabs.run(EXE,'new_version',[state()])
    assert visible['controls']['menu-update'][0] > visible['controls']['menu-help'][0]
    assert 'update-install' not in visible['controls'] # no automatically opened menu
    # A version can arrive many frames after startup without restarting the UI.
    later=tabs.run(EXE,'arrived_while_running',[state(frame=15)])
    assert 'menu-update' in later['controls']
    for scale in (1,1.5,2):
        menu=tabs.run(EXE,f'menu_{scale}',[state()]+tabs.click(6,'menu-update'),scale=scale)
        assert 'update-install' in menu['controls'] and 'update-notes' in menu['controls']
        notes=tabs.run(EXE,f'notes_{scale}',[state()]+tabs.click(6,'menu-update')+
                       [dict(frame=12,op='hover',target='update-notes')],scale=scale,frames=40)
        assert 'update-notes-content' in notes['controls'],notes['controls']
    downloading=tabs.run(EXE,'downloading',[state(downloading=True,received=420)]+tabs.click(6,'menu-update'))
    assert 'update-cancel' in downloading['controls']
    cancelled=tabs.run(EXE,'download_cancel',[state(downloading=True,received=420)]+
                       tabs.click(6,'menu-update')+tabs.click(12,'update-cancel'))
    assert not cancelled['update']['downloading'] and cancelled['update']['status']=='下载已取消'
    retry=tabs.run(EXE,'retry',[state(error=True,status='更新失败：下载内容不完整')]+
                   tabs.click(6,'menu-update')+tabs.click(12,'update-install'))
    assert retry['update']['downloading']
    about=tabs.run(EXE,'about',[dict(frame=2,op='update-state')]+tabs.click(6,'menu-help')+
                   tabs.click(12,'menu-about')+tabs.click(19,'about-check-update'),frames=32)
    assert about['update']['status']=='当前已是最新版本'
    assert 'about-check-update' in about['controls'] and 'about-install-update' not in about['controls']
    dirty=[dict(frame=2,op='set',id=2,path='/_string',value='未保存的更新测试'),state(frame=5,ready=True)]
    cancel=tabs.run(EXE,'unsaved_cancel',dirty+tabs.click(14,'confirm-cancel'),frames=30)
    assert cancel['dirty'] and not cancel['update']['installPending'] and not cancel['update']['exitRequested']
    for choice in ('confirm-save','confirm-discard'):
        closed=tabs.run(EXE,'unsaved_'+choice,dirty+tabs.click(14,choice),frames=30)
        assert not closed['dirty'] and closed['update']['installPending'],closed['update']
    print('PASS update menus, delayed arrival, notes at 3 scales, cancel/retry, about and unsaved choices')
    extra_tests()
    about_layout_tests()
    about_update_tests()
    cumulative_notes_tests()
    history_tests()


def history_tests():
    current=re.search(r'VK_EDITOR_VERSION "([^"]+)"',(ROOT/'gui_imgui/app_version.h').read_text()).group(1)
    release={**RELEASE,'version':current,'notes':'- 当前版本说明','history':[
        dict(version='1.0.1',notes='- 最早版本说明'),
        dict(version='1.0.2',notes='\n'.join(f'- 历史改进 {n}：保留中文说明并支持滚动查看。' for n in range(60)))],
        'downloadUrl':BASE+f'/releases/download/v{current}/vk_ui_editor.exe','releaseUrl':BASE+f'/releases/tag/v{current}'}
    expected='\n\n'.join('v'+entry['version']+'\n'+entry['notes'] for entry in
                        [release,release['history'][1],release['history'][0]])
    opening=tabs.click(6,'menu-help')+tabs.click(12,'menu-about')+tabs.click(19,'about-history')
    setup=[dict(frame=2,op='update-state',latest=release,checkSucceeded=True)]
    for scale in (1,1.5,2):
        actions=setup+opening
        base=tabs.run(EXE,f'history_current_{scale}',actions,scale=scale,frames=36)
        assert not base['update']['available'] and base['update']['historyNotes']==expected
        assert 'menu-update' not in base['controls'] and 'about-install-update' not in base['controls']
        content,pane,close=(base['controls'][key] for key in ('history-content','history-scroll','history-close'))
        assert content[3]-content[1] > pane[3]-pane[1]
        assert pane[0] <= content[0] and content[2] <= pane[2]
        assert pane[3] <= close[1]
        scrolled=tabs.run(EXE,f'history_scroll_{scale}',actions+[
            dict(frame=28,op='hover',target='history-scroll'),dict(frame=30,op='wheel',ticks=-8)],scale=scale,frames=44)
        assert scrolled['controls']['history-content'][1] < content[1]-1
    for name,closing in (('button',tabs.click(28,'history-close')),('escape',tabs.key(28,'escape'))):
        closed=tabs.run(EXE,'history_close_'+name,setup+opening+closing,frames=38)
        assert 'history-content' not in closed['controls'] and 'about-history' in closed['controls']
        reopened=tabs.run(EXE,'history_reopen_'+name,setup+opening+closing+tabs.click(40,'about-history'),frames=50)
        assert 'history-content' in reopened['controls'] and reopened['update']['historyNotes']==expected
    failed_state=dict(frame=26,op='update-state',latest=release,status='更新失败：网络不可用',checkSucceeded=False)
    failed=tabs.run(EXE,'history_refresh_failed',setup+opening+[failed_state],frames=38)
    assert 'history-status' in failed['controls'] and failed['update']['historyNotes']==expected
    retried=tabs.run(EXE,'history_refresh_retry',setup+opening+[failed_state]+tabs.click(32,'history-refresh'),frames=44)
    assert retried['update']['checkSucceeded'] and retried['update']['downloadStarts']==0
    assert 'history-status' not in retried['controls'] and retried['update']['historyNotes']==expected
    empty=tabs.run(EXE,'history_empty_failed',[dict(frame=2,op='update-state')]+opening+[
        dict(frame=26,op='update-state',status='更新失败：网络不可用')],frames=38)
    assert 'history-status' in empty['controls'] and 'history-empty' in empty['controls']
    loading=tabs.run(EXE,'history_loading',[dict(frame=2,op='update-state',busy=True)]+opening,frames=36)
    assert 'history-loading' in loading['controls'] and 'history-empty' not in loading['controls']
    disabled=tabs.run(EXE,'history_disabled',[dict(frame=2,op='update-state',enabled=False)]+opening,frames=36)
    assert 'history-empty' in disabled['controls'] and not disabled['update']['checkSucceeded']
    for name,history in (('missing',None),('invalid',[dict(version=current,notes='重复当前版本')])):
        value={k:v for k,v in release.items() if k!='history'}
        if history is not None:value['history']=history
        fallback=tabs.run(EXE,'history_'+name,[dict(frame=2,op='update-state',latest=value,checkSucceeded=True)]+opening,frames=36)
        assert fallback['update']['historyNotes'].startswith('历史更新说明不可用')
        assert fallback['update']['historyNotes'].endswith(release['notes'])
    narrow=tabs.run(EXE,'history_narrow',setup+[dict(frame=3,op='viewport-size',width=800,height=600)]+opening,scale=2,frames=40)
    for key in ('history-scroll','history-close','history-refresh'):
        left,top,right,bottom=narrow['controls'][key]
        assert 0 <= left < right <= 800 and 0 <= top < bottom <= 600
    print('PASS complete history on current version, scrolling at 3 scales, close/reopen, retry, loading and fallback')


def cumulative_notes_tests():
    current=re.search(r'VK_EDITOR_VERSION "([^"]+)"',(ROOT/'gui_imgui/app_version.h').read_text()).group(1)
    major,minor,patch=map(int,current.split('.'))
    latest=f'{major+1}.0.0'
    older=f'{major}.{minor}.{patch+1}'
    newer=f'{major}.{minor}.{patch+2}'
    entries=[dict(version=older,notes='\n'.join(f'- 较早版本改进 {n}：保留中文说明和换行。' for n in range(12))),
             dict(version=current,notes='已安装的内容不应出现'),
             dict(version=newer,notes='\n'.join(f'- 较新版本改进 {n}：兼容旧版更新和人工说明。' for n in range(12)))]
    release={**RELEASE,'version':latest,'notes':'- 最新版本改进\n- 汇总尚未升级的版本说明','history':entries,
             'downloadUrl':BASE+f'/releases/download/v{latest}/vk_ui_editor.exe','releaseUrl':BASE+f'/releases/tag/v{latest}'}
    expected='\n\n'.join('v'+e['version']+'\n'+e['notes'] for e in
                        [dict(version=latest,notes=release['notes']),entries[2],entries[0]])
    opening=tabs.click(6,'menu-update')+[dict(frame=12,op='hover',target='update-notes')]
    for scale in (1,1.5,2):
        actions=[dict(frame=2,op='update-state',release=release)]+opening
        base=tabs.run(EXE,f'cumulative_notes_{scale}',actions,scale=scale,frames=42)
        assert base['update']['displayNotes']==expected
        content=base['controls']['update-notes-content'];pane=base['controls']['update-notes-scroll']
        assert content[3]-content[1] > pane[3]-pane[1]
        assert pane[0]<=content[0] and content[2]<=pane[2]
        scrolled=tabs.run(EXE,f'cumulative_notes_scroll_{scale}',actions+
                         [dict(frame=30,op='hover',target='update-notes-scroll'),dict(frame=32,op='wheel',ticks=-6)],scale=scale,frames=54)
        assert scrolled['update']['displayNotes']==expected
        assert scrolled['controls']['update-notes-content'][1] < content[1]-1
    for name,history in (('missing',None),('invalid',[dict(version=latest,notes='重复目标版本')])):
        value={k:v for k,v in release.items() if k!='history'}
        if history is not None:value['history']=history
        fallback=tabs.run(EXE,'cumulative_notes_'+name,[dict(frame=2,op='update-state',release=value)]+opening,frames=42)
        assert fallback['update']['available'] and 'update-notes-content' in fallback['controls']
        assert fallback['update']['displayNotes'].startswith('历史更新说明不可用')
        assert fallback['update']['displayNotes'].endswith(release['notes'])
    print('PASS cumulative note groups, installed-version exclusion, scrolling at 3 scales and legacy fallback')


def about_layout_tests():
    opening=tabs.click(6,'menu-help')+tabs.click(12,'menu-about')
    checked=opening+tabs.click(19,'about-check-update')

    def layout(report, show_status):
        c=report['controls']
        feedback,version,separator,footer,close=(c['about-'+key] for key in
            ('feedback','version','separator','footer','close'))
        check=c['about-check-update']
        history=c['about-history']
        pid=c['about-window-pid']
        assert check[2] < history[0] and history[2] <= footer[2]
        assert abs(check[1]-history[1]) <= 1 and abs(check[3]-history[3]) <= 1
        assert feedback[3] <= version[1] and version[2] < check[0]
        assert abs((version[1]+version[3])-(check[1]+check[3])) <= 2
        assert max(version[3],check[3],history[3]) <= pid[1] < pid[3] <= separator[1] <= close[1]
        assert abs(pid[0]-version[0]) <= 1 and pid[2] <= footer[2]
        assert abs(close[2]-footer[2]) <= 2 and close[3] <= footer[3]
        first_button=close
        if 'about-install-update' in c:
            install=c['about-install-update']
            assert footer[0] <= install[0] and install[2] < close[0]
            assert abs(install[1]-close[1]) <= 1 and abs(install[3]-close[3]) <= 1
            assert abs((install[2]-install[0])-(close[2]-close[0])) <= 1
            assert separator[1] <= install[1]
            first_button=install
        assert ('about-status' in c) == show_status
        if show_status:
            status=c['about-status']
            assert footer[0] <= status[0] and status[2] < first_button[0]
            assert close[1] <= status[1] < close[3] and status[3] <= footer[3]
        return footer[2]-footer[0],close[2]-close[0],footer[3]-footer[1]

    for scale in (1,1.5,2):
        automatic='可更新至 2.0.0'
        hidden=tabs.run(EXE,f'about_hidden_{scale}',[state(status=automatic,checkSucceeded=True)]+opening,scale=scale)
        base_width,button_width,base_height=layout(hidden,False)
        assert hidden['update']['status']==automatic
        assert 'about-install-update' not in hidden['controls']
        available=tabs.run(EXE,f'about_available_{scale}',[state()]+checked,scale=scale,frames=32)
        layout(available,True)
        assert available['update']['status']==automatic
        assert available['update']['checkSucceeded']
        assert 'about-install-update' in available['controls']
        old_button,new_button=hidden['controls']['about-check-update'],available['controls']['about-check-update']
        assert all(abs((new_button[i+2]-new_button[i])-(old_button[i+2]-old_button[i]))<=1 for i in (0,1))
        long_error='更新失败：无法连接更新服务器，请检查网络连接后重试。详细信息：'+('网络请求超时，连接暂时不可用。'*6)
        failed=tabs.run(EXE,f'about_long_error_{scale}',[state()]+checked+
                        [state(frame=24,error=True,status=long_error)],scale=scale,frames=34)
        width,close_width,height=layout(failed,True)
        assert abs(width-base_width)<=2 and abs(close_width-button_width)<=2
        assert height > base_height*2 and failed['update']['status']==long_error
        assert failed['update']['available'] and not failed['update']['checkSucceeded']
        assert 'about-install-update' not in failed['controls']

    checking=tabs.run(EXE,'about_checking',[state()]+checked+
                      [state(frame=24,busy=True,status='正在检查更新…')]+tabs.click(28,'about-check-update'),frames=36)
    layout(checking,True)
    assert checking['update']['busy'] and not checking['update']['checkSucceeded']
    assert 'about-install-update' not in checking['controls']
    for name,closing in (('button',tabs.click(27,'about-close')),('escape',tabs.key(27,'escape'))):
        reopened=tabs.run(EXE,'about_reopen_'+name,[state()]+checked+closing+
                         tabs.click(34,'menu-help')+tabs.click(40,'menu-about'),frames=50)
        layout(reopened,False)
        assert reopened['update']['status']=='可更新至 2.0.0'
        assert 'about-check-update' in reopened['controls'] and 'about-install-update' not in reopened['controls']
    disabled=tabs.run(EXE,'about_busy_check_disabled',[state(downloading=True,status='正在下载更新…')]+checked,frames=32)
    layout(disabled,False)
    assert disabled['update']['downloading'] and disabled['update']['status']=='正在下载更新…'
    print('PASS about layout at 3 scales, manual status visibility, long messages, reopen and disabled check')


def about_update_tests():
    checked=tabs.click(6,'menu-help')+tabs.click(12,'menu-about')+tabs.click(19,'about-check-update')
    rechecked=tabs.run(EXE,'about_check_again',[state()]+checked+tabs.click(26,'about-check-update'),frames=34)
    assert rechecked['update']['checkSucceeded'] and rechecked['update']['downloadStarts']==0
    assert 'about-check-update' in rechecked['controls'] and 'about-install-update' in rechecked['controls']
    install=checked+tabs.click(26,'about-install-update')
    started=tabs.run(EXE,'about_start_update',[state()]+install,frames=34)
    assert started['update']['downloading'] and started['update']['downloadStarts']==1
    assert not any(key.startswith('about-') for key in started['controls'])
    assert 'menu-update' in started['controls']
    cancelled=tabs.run(EXE,'about_update_cancel_from_menu',[state()]+install+
                       tabs.click(34,'menu-update')+tabs.click(40,'update-cancel'),frames=48)
    assert not cancelled['update']['downloading'] and cancelled['update']['downloadStarts']==1
    assert cancelled['update']['status']=='下载已取消'
    reopened=tabs.run(EXE,'about_reopen_during_download',[state()]+install+
                      tabs.click(34,'menu-help')+tabs.click(40,'menu-about')+tabs.click(46,'about-check-update'),frames=54)
    assert reopened['update']['downloading'] and reopened['update']['downloadStarts']==1
    assert 'about-check-update' in reopened['controls'] and 'about-install-update' not in reopened['controls']
    for name,flags in (('busy',dict(downloading=True)),('pending',dict(installPending=True))):
        disabled=tabs.run(EXE,'about_update_disabled_'+name,[state()]+checked+
                         [state(frame=24,checkSucceeded=True,**flags)]+tabs.click(28,'about-install-update'),frames=36)
        assert disabled['update']['downloadStarts']==0 and 'about-install-update' in disabled['controls']
        assert 'about-close' in disabled['controls']
    for choice in ('cancel','save','discard'):
        report=tabs.run(EXE,'about_update_unsaved_'+choice,[
            dict(frame=2,op='set',id=2,path='/_string',value='关于弹窗更新前未保存'),state(frame=3)]+install+
            [state(frame=32,ready=True)]+tabs.click(40,'confirm-'+choice),frames=48)
        assert report['update']['downloadStarts']==1
        if choice=='cancel':
            assert report['dirty'] and not report['update']['installPending'] and not report['update']['exitRequested']
        else:
            assert not report['dirty'] and report['update']['installPending']
    print('PASS about update starts once, closes popup, uses menu cancellation and existing unsaved choices')


def extra_tests():
    narrow=tabs.run(EXE,'notes_narrow',[state(),dict(frame=3,op='viewport-size',width=800,height=600)]+
                    tabs.click(8,'menu-update')+[dict(frame=14,op='hover',target='update-notes')],frames=42)
    assert 'update-notes-content' in narrow['controls']
    from gui_inspector_edit import fixture
    external=fixture();external[2]['_string']=external[2]['_N$string']='外部已修改'
    conflict=tabs.run(EXE,'unsaved_save_failure',[
        dict(frame=2,op='set',id=2,path='/_string',value='本地修改'),
        dict(frame=4,op='external-write',path=str(tabs.WORKING),document=external),
        state(frame=6,ready=True)]+tabs.click(14,'confirm-save'),frames=30)
    assert conflict['dirty'] and conflict['running'] and not conflict['update']['installPending']
    resumed=tabs.run(EXE,'save_failure_then_discard',[
        dict(frame=2,op='set',id=2,path='/_string',value='本地修改'),
        dict(frame=4,op='external-write',path=str(tabs.WORKING),document=external),
        state(frame=6,ready=True)]+tabs.click(14,'confirm-save')+tabs.click(22,'confirm-discard'),frames=34)
    assert resumed['running'] and not resumed['update']['installPending']


if __name__=='__main__':main()
