"""External writes use the filesystem; reloads/undo use production GUI paths."""
import argparse
import json
from pathlib import Path
from gui_directory_refresh import Runner, action, document, checkpoints

ROOT = Path(__file__).resolve().parents[1]

def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('--exe',type=Path,default=ROOT/'gui_imgui/build/vk_ui_editor_debug.exe')
    args=parser.parse_args()
    runner=Runner(args.exe)
    root,source=runner.project('external_reload')
    state={'version':2,'active_workspace':1,'workspaces':[
        {'id':i,'prefab_root':str(root),'current':str(source),'result_mode':'directory'} for i in (1,2)]}
    a,b,c,d,e=document('External A'),document('External B'),document('External C'),document('External D'),document('External E')
    def wait(frame,**kw): return action(frame,'wait-directory-refresh',**kw)
    actions=[wait(1,idle=True),action(2,'wait-workspace-ready',tab=2),
        action(3,'set',id=2,path='/_string',value='Local unsaved'),
        action(4,'external-write',path=str(source),document=a),
        wait(5,document=a,externalReloads=1),action(6,'directory-checkpoint'),
        action(7,'undo'),wait(8,externalChecks=4),action(9,'directory-checkpoint'),
        action(10,'redo'),action(11,'external-write',path=str(source),document=b),
        wait(12,document=b,externalReloads=2),action(13,'directory-checkpoint'),
        action(14,'undo'),action(15,'undo'),action(16,'directory-checkpoint'),
        action(17,'redo'),action(18,'redo'),
        action(19,'external-write',path=str(source),document=[]),
        wait(20,externalError=True),action(21,'directory-checkpoint'),
        action(22,'external-write',path=str(source),document=c),
        wait(23,document=c,externalReloads=3),action(24,'directory-checkpoint'),
        action(25,'external-remove',path=str(source)),wait(26,externalError=True),action(27,'directory-checkpoint'),
        action(28,'external-write',path=str(source),document=d),wait(29,document=d,externalReloads=4),action(30,'directory-checkpoint'),
        action(31,'external-write',path=str(source),document=d),wait(32,additionalExternalChecks=2),action(33,'directory-checkpoint'),
        action(34,'set',id=2,path='/_string',value='Saved locally'),action(35,'save'),wait(36,additionalExternalChecks=2),action(37,'directory-checkpoint'),
        action(38,'external-write-text',path=str(source),text='['),wait(39,externalError=True),action(40,'directory-checkpoint'),
        action(41,'ai-config'),action(42,'ai-test-begin'),
        action(43,'external-write',path=str(source),document=e),wait(44,document=e,externalReloads=5),action(45,'directory-checkpoint'),
        action(46,'ai-test-call',tool='prefab_get_context',args={}),action(47,'ai-test-complete')]
    report=runner.run('automatic_reload_undo',root,source,actions,state=state)
    samples=checkpoints(report)
    assert len(samples)==12
    expected=['External A','Local unsaved','External B','Local unsaved','External B','External C','External C','External D','External D','Saved locally','Saved locally','External E']
    for sample,text in zip(samples,expected):
        for page in sample['workspaces']:
            assert page['document'][2]['_string']==text,(text,page)
            assert page['canUndo'],page
            assert page['dirty']==(text=='Local unsaved'),page
    assert samples[1]['externalReloads']==1,'undo must not trigger a reload loop'
    assert samples[4]['externalReloads']==2,'invalid file must not enter history'
    assert samples[8]['externalReloads']==4 and samples[9]['externalReloads']==4,'duplicates/self-save must not reload'
    assert json.loads(source.read_text(encoding='utf-8'))==e
    print('PASS automatic external reload, shared tabs, unsaved undo/redo, duplicate/self-save detection, deletion/partial-write recovery and active AI')

if __name__=='__main__': main()
