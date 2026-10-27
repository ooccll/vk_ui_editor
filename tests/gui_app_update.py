"""Update menu/notes/progress and unsaved exit with the real ImGui input driver."""
from pathlib import Path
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
    dirty=[dict(frame=2,op='set',id=2,path='/_string',value='未保存的更新测试'),state(frame=5,ready=True)]
    cancel=tabs.run(EXE,'unsaved_cancel',dirty+tabs.click(14,'confirm-cancel'),frames=30)
    assert cancel['dirty'] and not cancel['update']['installPending'] and not cancel['update']['exitRequested']
    for choice in ('confirm-save','confirm-discard'):
        closed=tabs.run(EXE,'unsaved_'+choice,dirty+tabs.click(14,choice),frames=30)
        assert not closed['dirty'] and closed['update']['installPending'],closed['update']
    print('PASS update menus, delayed arrival, notes at 3 scales, cancel/retry, about and unsaved choices')
    extra_tests()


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
