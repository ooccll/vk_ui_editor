"""Regression: failed registration then edit; missing intermediate title parent; paged prereads."""
import json
import os
from pathlib import Path
from PIL import Image
import gui_workspace_tabs as tabs
from gui_ai_commands import action, command, tool
from gui_inspector_edit import node, label, ref

ROOT=Path(__file__).resolve().parents[1]
OUT=ROOT/'tests/out/reference_prerequisites'


def main():
    prefabs=OUT/'project/assets/Prefab';prefabs.mkdir(parents=True,exist_ok=True)
    source=prefabs/'Title.prefab'
    data=[{'__type__':'cc.Prefab','data':ref(1)},node('Root',children=(2,6)),
          node('WidgetTitle',parent=1,children=(3,)),node('ImgTitle',parent=2,children=(4,)),
          node('LabelTitle',parent=3,components=(5,)),label(4,'TITLE'),node('WidgetAniRightTop',parent=1)]
    data[1]['_contentSize'].update(width=1600,height=900)
    data[2]['_trs']['array'][:2]=[-35,139];data[3]['_trs']['array'][0]=-28
    source.write_text(json.dumps(data),encoding='utf-8')
    image=OUT/'reference.png';Image.new('RGBA',(1600,900),(30,30,30,255)).save(image)
    os.environ['PREFAB_AI_DISABLE_DISCOVERY']='1';os.environ['PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR']=str(OUT/'bridge');tabs.OUT=OUT
    exe=ROOT/'gui_imgui/build/vk_ui_editor_debug.exe'
    groups=[{'key':'title','nodes':[{'id':2}],'checks':['position','center']}]
    def register(frame,bad=False,**kw):
        return command(frame,'reference.review.register',{'reference':{'id':-2},'scope':{'id':1},
            'groups':groups+([{'key':'other','nodes':[{'id':6}],'checks':['position']}] if bad else [])},**kw)
    operation={'op':'set_property','object':{'id':2},'path':'/@position','value':{'x':28,'y':145,'z':0}}
    def edit(frame,**kw):return tool(frame,'apply_operations',args={'operations':[operation],**kw})
    def query(frame,ids,**kw):
        params={'detail':'compact','include':['layout'],'select':{'any':[{'field':'id','op':'exact','value':i} for i in ids]}}
        params.update(kw.pop('params',{}))
        return command(frame,'node.query',params,omitExpectedRevision=True,**kw)
    def run(name,actions):
        report=tabs.run(exe,name,[action(2,'drop-files',target='preview-view',paths=[str(image)]),action(5,'ai-test-begin')]+actions,
            source=source,root=prefabs,reset=False,frames=max(a['frame'] for a in actions)+8)
        assert json.loads(source.read_text())==data
        events=[e for e in report['events'] if e['op']=='ai-test-call']
        return report,[e['result'] for e in events]

    report,r=run('failed_registration_blocks_every_edit',[
        register(8,True),edit(10,finishEditing=True),command(12,'property.apply',{'operations':[operation]}),
        command(14,'node.delete',{'nodes':[{'id':6}]}),tool(16,'finish_editing',args={}),tool(18,'finish_task',args={}),
        tool(20,'get_context',args={}),register(22),edit(24),query(26,[2,4]),edit(28),query(30,[1,3]),edit(32)])
    issue=next(g for g in r[0]['error']['details']['groups'] if g['group']=='other')
    assert issue['reason']=='no_visible_targets' and issue['nodes'][0]['object']['id']==6
    assert issue['nodes'][0]['name']=='WidgetAniRightTop' and issue['nodes'][0]['reason']=='no_visual_content'
    assert all(x['error']['code']=='reference_registration_required' for x in r[1:4])
    assert all(x['error']['code']=='verification_required' for x in r[4:6])
    assert r[6]['revision']==1 and r[6]['verification']['referenceReview']['pendingRegistrations']
    assert r[7]['ok'] and not r[7]['verification']['referenceReview']['pendingRegistrations']
    assert r[8]['error']['code']==r[10]['error']['code']=='reference_layout_required'
    assert {x['id'] for x in r[10]['error']['details']['missing']}=={1,3}
    assert r[-1]['ok'] and r[-1]['revision']==2
    assert report['document'][2]['_trs']['array'][:2]==[28,145] and report['document'][3]['_trs']['array'][0]==-28

    report,r=run('schema_failure_retains_pending',[
        command(8,'reference.review.register',{'reference':{'id':-2},'scope':{'id':1},'groups':[]}),edit(10),
        tool(12,'get_context',args={}),register(14),query(16,[1,2,3,4]),edit(18)])
    assert r[0]['error']['code']=='invalid_arguments' and r[1]['error']['code']=='reference_registration_required'
    assert r[2]['verification']['referenceReview']['pendingRegistrations'] and r[-1]['ok']

    report,r=run('partial_pages_and_old_receipt',[
        register(8),query(10,[1,2,3,4],params={'limit':1},record='first'),edit(12),
        query(14,[1,2,3,4],params={'limit':1},requestFrom='first'),edit(16),
        query(18,[1,2,3,4],params={'offset':1,'limit':1},record='second'),edit(20),
        query(22,[1,2,3,4],params={'offset':2,'limit':2}),edit(24),
        tool(26,'apply_operations',args={'operations':[dict(operation,value={'x':29,'y':145,'z':0})]}),
        query(28,[1,2,3,4],params={'limit':1},requestFrom='first'),
        tool(30,'apply_operations',args={'operations':[dict(operation,value={'x':30,'y':145,'z':0})]})])
    assert r[1]['hasMore'] and r[3]['replayed']
    for i in [2,4,6,9,11]:assert r[i]['error']['code']=='reference_layout_required',(i,r[i])
    assert r[8]['ok'] and r[10]['replayed']
    assert report['document'][2]['_trs']['array'][:2]==[28,145]

    # Reading identity and declared Position still does not read effective layout.
    _,r=run('properties_not_layout',[
        register(8),command(10,'node.query',{'detail':'compact','properties':[{'keys':['position']}]}),edit(12),
        query(14,[1,2,3,4]),command(16,'reference.update',{'object':{'id':-2},'x':1}),edit(18)])
    assert r[2]['error']['code']==r[-1]['error']['code']=='reference_layout_required'
    report,r=run('pending_blocks_save_and_cut',[
        register(8,True),command(10,'document.save',{}),command(12,'node.cut',{'nodes':[{'id':2}]}),
        tool(14,'get_context',args={})])
    assert r[1]['error']['code']==r[2]['error']['code']=='reference_registration_required'
    assert r[3]['revision']==1 and report['document']==data and not report['dirty']
    _,r=run('registration_receipt_does_not_clear_failed_intent',[
        register(8,record='good'),register(10,requestFrom='good'),edit(12),
        register(14,True,requestFrom='good'),edit(16),register(18),query(20,[1,2,3,4]),edit(22)])
    assert r[1]['replayed'] and r[2]['error']['code']=='reference_layout_required'
    assert r[3]['error']['code']=='duplicate_request' and r[4]['error']['code']=='reference_registration_required'
    assert r[-1]['ok']
    print('PASS failed registration is sticky; mutation/finish blocked; exact groups; fresh complete parent-child prereads')


if __name__=='__main__':main()
