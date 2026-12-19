'use strict';
const assert = require('assert');
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const cp = require('child_process');
const worker = require('../tools/ccreator_export');
const root = path.resolve(__dirname, '..'), out = path.join(root, 'tests', 'out', 'ccreator_export');
const original = process.env.PREFAB_PREVIEW_CCREATOR_TEST_EXPORTER || 'G:\\HD\\sword3-products\\tools\\CocosCreator\\project\\packages\\creator-luacpp-support';
const dxProject = process.env.PREFAB_PREVIEW_CCREATOR_TEST_DX_PROJECT || 'M:\\jx3ue\\JX3Client\\Tools\\CocosCreator\\project_hd';
const defaults = JSON.parse(/R"COMPS\((.*?)\)COMPS"/s.exec(fs.readFileSync(path.join(root, 'gui_imgui', 'inspector_schema_data.h'), 'utf8'))[1]);
let checks = 0;
function check(condition, message) {assert(condition, message); checks++;}
function write(filename, data) {fs.mkdirSync(path.dirname(filename), {recursive: true}); fs.writeFileSync(filename, typeof data === 'string' || Buffer.isBuffer(data) ? data : JSON.stringify(data, null, 2));}
function copyDirectory(source, target) {
  fs.mkdirSync(target, {recursive: true});
  for (const e of fs.readdirSync(source, {withFileTypes: true})) {
    if (e.isDirectory()) copyDirectory(path.join(source, e.name), path.join(target, e.name));
    else fs.copyFileSync(path.join(source, e.name), path.join(target, e.name));
  }
}
function setup(name = '中文 工程') {
  const home = path.join(out, name), project = path.join(home, 'project'), target = path.join(home, '客户端');
  const plugin = path.join(project, 'packages', 'creator-luacpp-support'), core = path.join(plugin, 'core');
  fs.mkdirSync(target, {recursive: true});
  copyDirectory(path.join(original, 'core', 'parser'), path.join(core, 'parser'));
  for (const file of ['CreatorReader.fbs', 'bin/flatc.exe']) {fs.mkdirSync(path.dirname(path.join(plugin, file)), {recursive: true}); fs.copyFileSync(path.join(original, file), path.join(plugin, file));}
  write(path.join(project, 'settings', 'creator-luacpp-support.json'), {path: path.sep + path.relative(core, target), autoBuild: true});
  write(path.join(project, 'settings', 'project.json'), {'collision-matrix': [[true]]});
  const prefab = path.join(project, 'assets', 'Prefab', '子目录', '测试.prefab');
  return {home, project, target, plugin, prefab, json: path.join(project, 'json', 'Prefab', '子目录', '测试.prefab.json'), binary: path.join(target, 'Prefab', '子目录', '测试.prefab.ccreator')};
}
const ref = i => ({__id__: i});
function fixture(components = []) {
  return [{__type__: 'cc.Prefab', data: ref(1)}, {__type__: 'cc.Node', _name: '测试根节点', _parent: null, _children: [], _components: components.map((_, i) => ref(i + 3)),
    _active: true, _opacity: 255, _color: {__type__: 'cc.Color', r: 255, g: 255, b: 255, a: 255}, _contentSize: {__type__: 'cc.Size', width: 100, height: 100}, _anchorPoint: {__type__: 'cc.Vec2', x: 0.5, y: 0.5},
    _trs: {array: [0, 0, 0, 0, 0, 0, 1, 1, 1, 1]}, _skewX: 0, _skewY: 0, groupIndex: 0, _prefab: ref(2), unknown: {unchanged: true}},
    {__type__: 'cc.PrefabInfo', root: ref(1), asset: ref(0), fileId: 'stable'}, ...components.map(c => ({node: ref(1), ...c}))];
}
function result(f, extra = {}) {return worker.run({prefab: f.prefab, defaults, cache_dir: path.join(out, '缓存'), ...extra});}
function fails(fn, expected) {let caught = ''; try {fn();} catch (e) {caught = e.message;} check(caught.includes(expected), 'Expected failure: ' + expected + ', got: ' + caught);}
function find(obj, key) {
  if (!obj || typeof obj !== 'object') return undefined;
  if (Object.hasOwn(obj, key)) return obj[key];
  for (const value of Object.values(obj)) {const found = find(value, key); if (found !== undefined) return found;}
}
const ids = {texture: '10000000-0000-4000-8000-000000000001', sprite: '10000000-0000-4000-8000-000000000002',
  font: '10000000-0000-4000-8000-000000000003', bmfont: '10000000-0000-4000-8000-000000000004', clip: '10000000-0000-4000-8000-000000000005',
  atlas: '10000000-0000-4000-8000-000000000006', atlasSprite: '10000000-0000-4000-8000-000000000007', spine: '10000000-0000-4000-8000-000000000008',
  spineAtlas: '10000000-0000-4000-8000-000000000009', map: '10000000-0000-4000-8000-000000000010'};
function spriteResource(assets) {
  write(path.join(assets, 'Fonts', '图片.png'), Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+a0eUAAAAASUVORK5CYII=', 'base64'));
  write(path.join(assets, 'Fonts', '图片.png.meta'), {uuid: ids.texture, importer: 'texture', type: 'sprite', subMetas: {'图片': {uuid: ids.sprite, importer: 'sprite-frame', rawTextureUuid: ids.texture,
    trimType: 'custom', trimThreshold: 1, rotated: false, width: 1, height: 1, rawWidth: 1, rawHeight: 1, trimX: 0, trimY: 0, offsetX: 0, offsetY: 0, borderTop: 0, borderBottom: 0, borderLeft: 0, borderRight: 0}}});
}
function ttfResource(assets) {
  write(path.join(assets, 'Fonts', '字体.ttf'), 'test font');
  write(path.join(assets, 'Fonts', '字体.ttf.meta'), {uuid: ids.font, importer: 'ttf-font'});
}
function resources(f) {
  const assets = path.join(f.project, 'assets');
  spriteResource(assets);
  ttfResource(assets);
  write(path.join(assets, 'Fonts', '位图.fnt'), 'info face="Test" size=32\ncommon lineHeight=32\npage id=0 file="图片.png"\nchars count=0');
  write(path.join(assets, 'Fonts', '位图.fnt.meta'), {uuid: ids.bmfont, importer: 'bitmap-font', textureUuid: ids.texture});
  write(path.join(assets, 'Animation', '改名动画.anim'), {__type__: 'cc.AnimationClip', _name: 'OldName', _duration: 1, sample: 60, speed: 1, wrapMode: 1, curveData: {}, events: []});
  write(path.join(assets, 'Animation', '改名动画.anim.meta'), {uuid: ids.clip, importer: 'animation-clip'});
  write(path.join(assets, 'UIAtlas2', '图集.plist'), '<plist><dict/></plist>');
  write(path.join(assets, 'UIAtlas2', '图集.plist.meta'), {uuid: ids.atlas, importer: 'asset', type: 'Texture Packer', rawTextureUuid: ids.texture,
    subMetas: {'图集帧.png': {...JSON.parse(fs.readFileSync(path.join(assets, 'Fonts', '图片.png.meta'), 'utf8')).subMetas['图片'], uuid: ids.atlasSprite}}});
  write(path.join(assets, 'Spine', '角色.json'), {skeleton: {spine: '3.8'}, bones: []});
  write(path.join(assets, 'Spine', '角色.json.meta'), {uuid: ids.spine, importer: 'spine', atlas: ids.spineAtlas});
  write(path.join(assets, 'Spine', '角色.atlas'), '角色.png\nsize: 1,1');
  write(path.join(assets, 'Spine', '角色.atlas.meta'), {uuid: ids.spineAtlas, importer: 'text'});
  write(path.join(assets, 'Maps', '场景.tmx'), '<map><tileset><image source="../Fonts/图片.png"/></tileset></map>');
  write(path.join(assets, 'Maps', '场景.tmx.meta'), {uuid: ids.map, importer: 'tiled-map'});
}

const f = setup(); resources(f); write(f.prefab, fixture());
const source = fs.readFileSync(f.prefab), first = result(f);
check(first.ok && fs.readFileSync(f.binary).toString('ascii', 4, 8) === 'CCRE', 'empty prefab generates valid binary');
check(fs.readFileSync(f.prefab).equals(source), 'generation does not rewrite prefab');
const meta = read(f.prefab + '.meta');
check(meta.ver === '1.3.2' && meta.importer === 'prefab' && meta.uuid, 'new prefab has compatible meta');
meta.extra = 'preserve'; write(f.prefab + '.meta', meta);
result(f); check(read(f.prefab + '.meta').uuid === meta.uuid && read(f.prefab + '.meta').extra === 'preserve', 'existing meta identity and unknown fields preserved');
check(!fs.existsSync(path.join(f.project, 'library')), 'offline export creates no Creator library');
check(read(path.join(f.project, 'temp', 'timeCreatorfiles'))[f.json] > 0, 'incremental compilation record updated');
const savedJson = fs.readFileSync(f.json), savedBinary = fs.readFileSync(f.binary);
const staged = result(f, {stage_only: true});
check(staged.json === savedJson.toString('utf8') && Buffer.from(staged.binary_base64, 'base64').equals(savedBinary), 'stage-only byte parity');
check(fs.readFileSync(f.json).equals(savedJson) && fs.readFileSync(f.binary).equals(savedBinary), 'stage-only leaves output unchanged');
const tombstone = fixture([
  {__type__: 'cc.Layout'},
  {__type__: 'cc.Label', _N$string: '保留组件', _isSystemFontUsed: true},
]);
tombstone[1]._components = [ref(4)];
tombstone[3] = null;
write(f.prefab, tombstone);
const tombstoneSource = fs.readFileSync(f.prefab);
const tombstoneResult = result(f);
check(tombstoneResult.ok && fs.readFileSync(f.binary).toString('ascii', 4, 8) === 'CCRE', 'null component slot is compacted for export');
check(fs.readFileSync(f.json, 'utf8').includes('保留组件'), 'component references are remapped after compaction');
check(fs.readFileSync(f.prefab).equals(tombstoneSource), 'null-slot export does not rewrite prefab');
const dangling = fixture([
  {__type__: 'cc.Layout'},
  {__type__: 'cc.Label', _N$string: '悬空引用', _isSystemFontUsed: true},
]);
dangling[3] = null;
write(f.prefab, dangling);
fails(() => result(f), '已删除对象');
write(f.prefab, fixture());
result(f);
fails(() => result(f, {source_hash: 'wrong'}), '再次保存');
const readDirectory = fs.readdirSync; let changedDuringScan = false;
fs.readdirSync = (dir, options) => {
  if (dir === path.join(f.project, 'assets') && !changedDuringScan) {
    changedDuringScan = true; const changed = fixture(); changed[1]._name = 'ExternalDuringScan'; write(f.prefab, changed);
  }
  return readDirectory(dir, options);
};
try {fails(() => result(f), '扫描期间'); check(fs.readFileSync(f.binary).equals(savedBinary), 'change during resource scan preserves old binary');}
finally {fs.readdirSync = readDirectory; write(f.prefab, fixture());}
write(f.prefab, fixture([{__type__: 'cc.Label', _N$string: '中文内容', _isSystemFontUsed: true}, {__type__: 'cc.LabelExt'}, {__type__: 'cc.SFX', pssPath: 'test.pss'}]));
result(f); let parsed = read(f.json);
check(find(parsed, 'gradientColor_bl').r === 255, 'legacy LabelExt missing colors use Creator defaults');
check(find(parsed, 'sfx').z === 0.5 && find(parsed, 'sfx').isPerspective === false, 'SFX missing fields use Creator defaults');
write(f.prefab, fixture([{__type__: 'cc.Sprite', _spriteFrame: {__uuid__: ids.sprite}}, {__type__: 'cc.Animation', _clips: [{__uuid__: ids.clip}], _defaultClip: {__uuid__: ids.clip}}]));
result(f); parsed = read(f.json);
check(find(parsed, 'spriteFrameName') === 'Fonts/图片.png', 'standalone sprite resolves offline');
check(find(parsed, 'anim').clips[0].name === '改名动画' && find(parsed, 'anim').defaultClip === '改名动画', 'animation import uses filename');
for (const [uuid, expected] of [[ids.font, 'TTF'], [ids.bmfont, 'BMFont']]) {
  write(f.prefab, fixture([{__type__: 'cc.Label', _N$string: 'font', _isSystemFontUsed: false, _N$file: {__uuid__: uuid}}]));
  result(f); check(find(read(f.json), 'fontType') === expected, expected + ' resolves offline');
}
write(f.prefab, fixture([{__type__: 'cc.Sprite', _spriteFrame: {__uuid__: ids.atlasSprite}}]));
result(f); check(find(read(f.json), 'spriteFrameName') === '图集帧.png', 'texture-packer atlas frame resolves offline');
write(f.prefab, fixture([{__type__: 'sp.Skeleton', _N$skeletonData: {__uuid__: ids.spine}}]));
result(f); parsed = read(f.json);
check(find(parsed, 'jsonFile') === 'creator/Spine/角色.json' && find(parsed, 'atlasFile') === 'creator/Spine/角色.atlas', 'Spine preserves original paths and metadata');
write(f.prefab, fixture([{__type__: 'cc.TiledMap', _tmxFile: {__uuid__: ids.map}}]));
result(f); check(find(read(f.json), 'tmxFilename') === 'creator/Fonts/图片.tmx', 'TiledMap retains original exporter path convention');
write(f.prefab, fixture());
const originalSchema = fs.readFileSync(path.join(f.plugin, 'CreatorReader.fbs'));
write(path.join(f.plugin, 'CreatorReader.fbs'), 'invalid schema');
const beforeCompilerFailure = fs.readFileSync(f.binary);
try {fails(() => result(f), '编译失败'); check(fs.readFileSync(f.binary).equals(beforeCompilerFailure), 'compiler failure preserves binary');}
finally {write(path.join(f.plugin, 'CreatorReader.fbs'), originalSchema);}
const jsonBefore = fs.readFileSync(f.json), binaryBefore = fs.readFileSync(f.binary);
write(f.prefab, fixture([{__type__: 'cc.Sprite', _spriteFrame: {__uuid__: 'missing-uuid'}}]));
fails(() => result(f), 'missing-uuid');
check(fs.readFileSync(f.json).equals(jsonBefore) && fs.readFileSync(f.binary).equals(binaryBefore), 'missing resource preserves old outputs');
write(f.prefab, fixture([{__type__: 'cc.ScrollView', content: null}])); fails(() => result(f), 'Content');
write(f.prefab, fixture());
const outside = path.join(f.home, 'outside.prefab'); write(outside, fixture()); fails(() => worker.projectFor(outside), '工程');
const alternate = f.prefab.slice(0, -7) + '-uppercase.PREFAB';
write(alternate, fixture([{__type__: 'cc.Label', _N$string: 'uppercase', _isSystemFontUsed: true}, {__type__: 'cc.LabelExt'}]));
check(worker.run({prefab: alternate, defaults, cache_dir: path.join(out, '缓存'), stage_only: true}).ok, 'uppercase prefab extension receives missing defaults');
fs.unlinkSync(alternate);
const oldRename = fs.renameSync, a = path.join(out, 'rollback-a'), b = path.join(out, 'rollback-b'); write(a, 'old-a'); write(b, 'old-b');
fs.renameSync = (from, to) => {if (to === b) throw Error('injected publish failure'); return oldRename(from, to);};
try {fails(() => worker.publish([[a, Buffer.from('new-a')], [b, Buffer.from('new-b')]]), 'injected');}
finally {fs.renameSync = oldRename;}
check(fs.readFileSync(a, 'utf8') === 'old-a' && fs.readFileSync(b, 'utf8') === 'old-b', 'partial publication rolls back');
const db = worker.createOfflineDb(f.project, '', defaults);
check(db.record(ids.texture).uuid === ids.texture, 'texture identity remains stable');
const lock = path.join(out, '缓存', 'project-' + crypto.createHash('sha256').update(fs.realpathSync(f.project).toLowerCase()).digest('hex').slice(0, 24) + '.lock');
write(lock, {pid: process.pid});
try {fails(() => result(f), '另一个工具窗口');} finally {fs.unlinkSync(lock);}
write(lock, {pid: 2147483647});
check(result(f).ok && !fs.existsSync(lock), 'stale worker lock recovers after terminated process');
conflictRegression();
if (fs.existsSync(dxProject)) dxExportRegression();
console.log('ccreator export: ' + checks + ' checks passed');
function dxExportRegression() {
  const home = path.join(out, 'DX导出工程'), project = path.join(home, 'Tools', 'CocosCreator', 'project_hd');
  const client = path.join(home, 'JX3Native', 'ui'), decoded = path.join(home, 'roundtrip');
  const assets = path.join(project, 'assets'), plugin = path.join(project, 'packages', 'creator-luacpp-support');
  fs.mkdirSync(client, {recursive: true});
  fs.mkdirSync(decoded, {recursive: true});
  const core = 'packages/creator-luacpp-support/core';
  copyDirectory(path.join(dxProject, core, 'parser'), path.join(project, core, 'parser'));
  const hoverDependencies = fs.existsSync(path.join(dxProject, core, 'parser/HoverFrameAnim.js'))
    ? ['packages/_common/lib/atlas-animation-groups.js'] : [];
  for (const relative of [core + '/Project.js', core + '/ProjectPaths.js', ...hoverDependencies,
    'packages/creator-luacpp-support/bin/flatc.exe', 'packages/creator-luacpp-support/CreatorReader.fbs',
    'packages/localization-editor/binding.js', 'packages/localization-editor/tables.js',
    'packages/font-scheme-editor/lib/catalog.js']) {
    write(path.join(project, relative), fs.readFileSync(path.join(dxProject, relative)));
  }
  write(path.join(project, 'project.json'), {version: '2.4.9', ui_solution: 'hd'});
  write(path.join(project, 'settings', 'project.json'), {'collision-matrix': [[true]]});
  write(path.join(project, 'settings', 'creator-luacpp-support.json'), {path: '../../../JX3Native/ui'});
  spriteResource(assets);
  ttfResource(assets);
  const compiler = path.join(plugin, 'bin', 'flatc.exe'), schema = path.join(plugin, 'CreatorReader.fbs');
  function readBinary(exported, name) {
    const unpack = cp.spawnSync(compiler, ['-t', '--strict-json', '--defaults-json', '-o', decoded, schema, '--', exported.binary_path], {encoding: 'utf8', windowsHide: true});
    check(unpack.status === 0, 'DX FlatBuffers readback: ' + (unpack.stderr || unpack.error));
    return read(path.join(decoded, name + '.prefab.json'));
  }

  const schemaText = fs.readFileSync(schema, 'utf8');
  {
    const name = 'FullscreenWidget';
    const prefab = path.join(assets, 'Samples', name + '.prefab');
    write(prefab, fixture([{__type__: 'cc.Widget', _N$targetType: 1, _N$sizeAnchorTargetType: 1,
      _alignFlags: 8, sizeAnchorWidth: true, sizeAnchorHeight: true}]));
    if (schemaText.includes('targetType:WidgetTargetType')) {
      const widget = find(readBinary(result({prefab}), name), 'widget');
      check(widget.targetType === 'Fullscreen' && widget.sizeAnchor.targetType === 'Fullscreen',
        'both fullscreen targets survive binary readback');
    } else fails(() => result({prefab}), 'r7137');
  }

  {
    const name = 'WrapLayout';
    const prefab = path.join(assets, 'Samples', name + '.prefab');
    const layout = {_N$layoutType: 4, _N$horizontalDirection: 2, _N$verticalDirection: 1};
    const writeLayout = fields => write(prefab, fixture([{__type__: 'cc.Layout', ...fields}]));
    writeLayout({...layout, _wrapRowReverse: 1, _wrapItemVerticalAlign: 0});
    const oldSchema = schemaText.replace(/,\s*Wrap\s*=\s*4\b/, '');
    if (oldSchema !== schemaText) {
      const before = fs.readFileSync(prefab);
      const output = result({prefab});
      const wrap = readBinary(output, name).root.object;
      check(wrap.layoutType === 'Wrap' && wrap.horizontalDirection === 2 &&
        wrap.verticalDirection === 1 && wrap.wrapRowReverse === 1 && wrap.wrapItemVerticalAlign === 0,
        'DX binary preserves Wrap and its four arrangement controls');
      check(fs.readFileSync(prefab).equals(before), 'Wrap export preserves its source prefab');

      writeLayout({_layoutType: 4, _horizontalDirection: 1});
      const legacy = readBinary(result({prefab}), name).root.object;
      check(legacy.layoutType === 'Wrap' && legacy.horizontalDirection === 1 &&
        legacy.verticalDirection === 1 && legacy.wrapRowReverse === -1 && legacy.wrapItemVerticalAlign === 2,
        'Wrap export reads legacy fields and uses the DX defaults for absent fields');

      try {
        write(schema, oldSchema);
        fails(() => result({prefab}), 'r7794');
      } finally {
        write(schema, schemaText);
      }
    } else fails(() => result({prefab}), 'r7794');
  }

  if (schemaText.includes('alignment:ButtonTipsAlignment = AUTO')) {
    const alignments = [
      [undefined, 1, 1], [0, 3, 'TOP_CENTER'], [1, 1, 1], [2, 2, 'TOP_LEFT'],
      [3, 3, 'TOP_CENTER'], [4, 4, 'TOP_RIGHT'], [5, 5, 'LEFT_CENTER'], [6, 6, 'RIGHT_CENTER'],
      [7, 7, 'BOTTOM_LEFT'], [8, 8, 'BOTTOM_CENTER'], [9, 9, 'BOTTOM_RIGHT'], [10, 10, 'MIDDLE'],
    ];
    for (const type of ['Button', 'Toggle']) {
      const name = type + 'HoverTips';
      const prefab = path.join(assets, 'Samples', name + '.prefab');
      for (const [source, exported, decodedEnum] of alignments) {
        write(prefab, fixture([{
          __type__: 'cc.' + type, buttonTipsEnabled: true, buttonTipsText: 'DX 悬停提示',
          buttonTipsPosition: 0, buttonTipsAlignment: source, buttonTipsOffsetX: -2, buttonTipsOffsetY: 7,
        }]));
        const before = fs.readFileSync(prefab), output = result({prefab});
        const tips = find(read(output.json_path), 'tips'), binaryTips = find(readBinary(output, name), 'tips');
        check(tips.alignment === exported && binaryTips.alignment === decodedEnum &&
          binaryTips.content === 'DX 悬停提示' && binaryTips.offsetX === -2 && binaryTips.offsetY === 7,
        type + ' exports the current HoverTips direction and preserves its text and offsets');
        check(fs.readFileSync(prefab).equals(before), 'legacy HoverTips export does not rewrite the prefab');
      }
    }
  }

  if (schemaText.includes('layoutMargin:LayoutMargin')) {
    const name = 'LayoutCellMargin';
    const prefab = path.join(assets, 'Samples', name + '.prefab');
    const source = path.join(assets, 'Samples', 'LayoutCellSource.prefab');
    const uuid = '40000000-0000-4000-8000-000000000002';
    const type = 'cc.LayoutCellMargin';
    write(source, fixture([{__type__: 'cc.Label', _string: '引用项', _isSystemFontUsed: true},
      {__type__: type, _N$marginLeft: 4, _N$marginTop: 6, _N$marginRight: 8, _N$marginBottom: 10}]));
    write(source + '.meta', {uuid, importer: 'prefab'});
    const data = fixture([{__type__: 'cc.Layout', _N$layoutType: 1}]);
    data[1]._children = [ref(4), ref(6), ref(8)];
    const item = (name, components) => ({...fixture()[1], _name: name, _parent: ref(1), _components: components});
    const linked = {...item('Linked', []), _prefab: ref(9)};
    delete linked._components;
    data.push(item('Cell', [ref(5)]), {__type__: type, node: ref(4), _N$marginLeft: 2.5, marginLeft: 18,
      marginTop: 3, _N$marginRight: 7, marginBottom: 11},
    item('Disabled', [ref(7)]), {__type__: type, node: ref(6), _enabled: false, _N$marginLeft: 26},
    linked, {__type__: 'cc.PrefabInfo', root: ref(8), asset: {__uuid__: uuid}, fileId: 'nested-margin'});
    write(prefab, data);
    const before = fs.readFileSync(prefab), output = result({prefab});
    for (const tree of [read(output.json_path), readBinary(output, name)]) {
      const [cell, disabled, nested] = tree.root.children;
      check(JSON.stringify(find(cell, 'layoutMargin')) === JSON.stringify({left: 2.5, top: 3, right: 7, bottom: 11}),
        'DX exports all four margins and honors the native storage key when both forms exist');
      check(!find(disabled, 'layoutMargin'), 'disabled DX margin is omitted');
      check(nested.object_type === 'Label' && JSON.stringify(find(nested, 'layoutMargin')) ===
        JSON.stringify({left: 4, top: 6, right: 8, bottom: 10}), 'linked DX prefab inherits the margins on its source root');
    }
    check(fs.readFileSync(prefab).equals(before), 'DX margin export leaves the source prefab unchanged');
  }

  if (fs.readFileSync(schema, 'utf8').includes('fixedHandleLength:bool')) {
    const name = 'AuthoredScrollBars';
    const prefab = path.join(assets, 'Samples', name + '.prefab');
    const data = fixture([{__type__: 'cc.ScrollView', _N$content: ref(4),
      horizontalScrollBar: ref(8), _N$verticalScrollBar: ref(12)}]);
    const node = (name, parent, children, components) => ({...fixture()[1], _name: name,
      _parent: ref(parent), _children: children.map(ref), _components: components.map(ref)});
    data[1]._children = [ref(4), ref(5), ref(9)];
    data.push(node('Content', 1, [], []), node('HorizontalTrack', 1, [6, 7], []),
      node('InteractiveHandle', 5, [], [13]), node('Back', 5, [], [14]),
      {__type__: 'cc.Scrollbar', node: ref(5), _N$handleButton: ref(13), decrementButton: ref(14),
        fixedHandleLength: true, _scrollStep: 7, wheelScrollStep: 32},
      node('VerticalTrack', 1, [10, 11], [12]), node('LegacyHandle', 9, [], [15]), node('Forward', 9, [], [16]),
      {__type__: 'cc.Scrollbar', node: ref(9), _N$handle: ref(15), incrementButton: ref(16)},
      {__type__: 'cc.Button', node: ref(6)}, {__type__: 'cc.Button', node: ref(7)},
      {__type__: 'cc.Sprite', node: ref(10)}, {__type__: 'cc.Button', node: ref(11)});
    data[5]._components = [ref(8)];
    write(prefab, data);
    const before = fs.readFileSync(prefab);
    const exported = result({prefab});
    for (const output of [read(exported.json_path), readBinary(exported, name)]) {
      const horizontal = find(output, 'horizontalScrollBar'), vertical = find(output, 'verticalScrollBar');
      check(horizontal.handlePath === 'InteractiveHandle' && horizontal.decrementButtonPath === 'Back' &&
        horizontal.fixedHandleLength === true && horizontal.scrollStep === 7 && horizontal.wheelScrollStep === 32,
      'DX native export preserves the authored horizontal scrollbar, including storage aliases');
      check(vertical.handlePath === 'LegacyHandle' && vertical.incrementButtonPath === 'Forward' &&
        (vertical.fixedHandleLength === false || vertical.fixedHandleLength === 0),
      'DX native export preserves the vertical scrollbar and legacy Sprite handle');
    }
    check(fs.readFileSync(prefab).equals(before), 'DX native export leaves authored scrollbar settings unchanged');
  }

  if (fs.existsSync(path.join(dxProject, core, 'parser/DragBindings.js'))) {
    const dragFile = path.join(assets, 'Samples', 'TargetDrag.prefab');
    const dragData = fixture([{__type__: 'cc.LuaBind', scriptPath: 'Lua/Test.lua', variables: [], variablesTable: [], constVariables: []}]);
    dragData[1]._children = [ref(4), ref(5)];
    dragData.push(
      {...fixture()[1], _name: 'Handle', _parent: ref(1), _components: [ref(6), ref(7)]},
      {...fixture()[1], _name: 'Target', _parent: ref(1)},
      {__type__: 'cc.Button', node: ref(4), transition: 0},
      {__type__: 'cc.ButtonTargetDrag', node: ref(4), _enabled: true, dragTarget: null}
    );
    for (const explicit of [false, true]) {
      dragData[7].dragTarget = explicit ? ref(5) : null;
      write(dragFile, dragData);
      const exported = result({prefab: dragFile});
      for (const output of [read(exported.json_path), readBinary(exported, 'TargetDrag')]) {
        const bind = find(output, 'luaBind');
        const paths = Object.fromEntries(bind.variables.map(v => [v.nodeName, v.nodePath]));
        check(paths._dragHandle_1 === 'Handle' && paths._dragTarget_1 === (explicit ? 'Target' : undefined) &&
          bind.constVariables.some(v => v.name === '_dragCount' && v.value === '1'), 'DX binds the drag handle and optional target');
      }
    }
    dragData[3].scriptPath = ' ';
    write(dragFile, dragData);
    fails(() => result({prefab: dragFile}), 'LuaBind');
    dragData[7]._enabled = false;
    write(dragFile, dragData);
    check(!JSON.stringify(readBinary(result({prefab: dragFile}), 'TargetDrag')).includes('_dragHandle_'),
      'disabled drag has no generated bindings and does not require a configured LuaBind');
  }

  const parserSource = fs.readFileSync(path.join(project, core, 'parser', 'ConvertFireToJson.js'), 'utf8');
  if (parserSource.includes('cc.NodeLoadPrefab-EditorOnly')) {
    const prefab = path.join(assets, 'Samples', 'EditorPrefabNote.prefab');
    const sprite = {__type__: 'cc.Sprite', _spriteFrame: {__uuid__: ids.sprite}};
    write(prefab, fixture([sprite]));
    const expected = result({prefab}, {stage_only: true});
    const iniSource = 'ui/Config/Default/示例.ini#动态节点';
    for (const prefabPath of ['Samples/仅编辑器使用.prefab', {__uuid__: 'missing-editor-only-prefab'}]) {
      write(prefab, fixture([{__type__: 'cc.NodeLoadPrefab-EditorOnly', _objFlags: 16, prefabPath, iniSource}, sprite]));
      const annotated = result({prefab}, {stage_only: true});
      check(annotated.json === expected.json && annotated.binary_base64 === expected.binary_base64,
        'DX editor-only prefab note and INI source leave JSON and ccreator unchanged');
      const converted = worker.convert(project, prefab, defaults, '');
      check(converted.loadedSources.size === 1 && converted.loadedSources.has(prefab),
        'DX editor-only prefab note does not load an export dependency');
    }

    const source = path.join(assets, 'Samples', 'EditorPrefabNoteSource.prefab');
    const uuid = '40000000-0000-4000-8000-000000000001';
    const toggle = fixture([{__type__: 'cc.Toggle', _N$target: ref(4)}]);
    toggle[1]._children = [ref(4)];
    toggle.push({...fixture()[1], _name: 'ToggleBackground', _parent: ref(1), _components: [ref(5)], _prefab: ref(6)},
      {...sprite, node: ref(4)}, {__type__: 'cc.PrefabInfo', root: ref(1), asset: ref(0), fileId: 'background'});
    write(source, toggle);
    write(source + '.meta', {uuid, importer: 'prefab'});
    const instance = path.join(assets, 'Samples', 'EditorPrefabNoteInstance.prefab');
    const parent = fixture();
    parent[1]._children = [ref(3)];
    const child = {...fixture()[1], _name: 'NestedToggle', _parent: ref(1), _prefab: ref(4)};
    delete child._components;
    parent.push(child, {__type__: 'cc.PrefabInfo', root: ref(3), asset: {__uuid__: uuid}, fileId: 'nested-note'});
    write(instance, parent);
    const baseline = result({prefab: instance}, {stage_only: true});
    check(find(JSON.parse(baseline.json), 'backgroundSpritePath') === 'Fonts/图片.png', 'DX nested Toggle exports its background');
    toggle[4]._components.unshift(ref(toggle.length));
    toggle.push({__type__: 'cc.NodeLoadPrefab-EditorOnly', _objFlags: 16, node: ref(4), prefabPath: 'Samples/仅编辑器使用.prefab', iniSource});
    write(source, toggle);
    const annotated = result({prefab: instance}, {stage_only: true});
    check(annotated.json === baseline.json && annotated.binary_base64 === baseline.binary_base64,
      'DX editor-only prefab note preserves a nested Toggle background even when listed first');
  }

  // A direct font reference exercises the DX parser's resource lookup.
  const prefab = path.join(assets, 'Samples', 'TtfLabel.prefab');
  const originalText = '需要保留的完整中文文案';
  write(prefab, fixture([{__type__: 'cc.Label', _string: originalText, _isSystemFontUsed: false,
    _N$file: {__uuid__: ids.font}, _N$overflow: 1, _enableWrapText: false, _autoTip: true}]));
  const label = readBinary(result({prefab}), 'TtfLabel');
  check(find(label, 'fontType') === 'TTF' && find(label, 'fontName') === 'Fonts/字体.ttf', 'DX binary resolves the referenced TTF asset');
  check(find(label, 'labelText') === originalText, 'DX binary preserves the full Label text');
  if (fs.readFileSync(schema, 'utf8').includes('autoTip:bool')) {
    const autoEtc = find(label, 'autoEtc');
    check(find(label, 'autoTip') === true && (autoEtc === false || autoEtc === 0), 'DX binary preserves the Tips-only Label settings');
  }

  for (const [name, enabled] of [['BlurOn', true], ['BlurOff', false], ['LegacySprite', undefined]]) {
    const prefab = path.join(assets, 'Samples', name + '.prefab');
    const extension = {__type__: 'cc.SpriteExt', ...(enabled !== undefined && {bBackgroundBlur: enabled})};
    write(prefab, fixture([{__type__: 'cc.Sprite', _spriteFrame: {__uuid__: ids.sprite}}, extension]));
    const exported = result({prefab});
    check(exported.binary_path === path.join(client, 'Samples', name + '.prefab.ccreator'), 'DX output resolves from the project directory');
    const serialized = read(exported.json_path);
    check(find(serialized, 'spriteFrameName') === 'Fonts/图片.png', 'DX resolves the sprite resource');
    const field = find(serialized, 'bBackgroundBlur');
    check(field === enabled || (enabled === undefined && field === false), 'DX export preserves the configured blur boolean');
    const value = find(readBinary(exported, name), 'bBackgroundBlur');
    check(enabled === true ? value === true : value === false || value === 0, 'DX binary blur flag follows the schema default');
  }

  if (fs.readFileSync(schema, 'utf8').includes('followGlobalUIAlpha:bool')) {
    const marker = enabled => ({__type__: 'cc.FollowGlobalUIAlpha', _enabled: enabled});
    const source = path.join(assets, 'Samples', 'AlphaSource.prefab');
    const sourceUuid = '10000000-0000-4000-8000-000000000011';
    const instance = path.join(assets, 'Samples', 'AlphaInstance.prefab');
    const parent = fixture();
    const nested = {...fixture()[1], _name: '同步实例', _parent: ref(1), _prefab: ref(4)};
    delete nested._components;
    parent[1]._children = [ref(3)];
    parent.push(nested, {__type__: 'cc.PrefabInfo', root: ref(3), asset: {__uuid__: sourceUuid}, fileId: 'alpha-source', sync: true});
    write(source + '.meta', {uuid: sourceUuid, importer: 'prefab'});
    write(instance, parent);
    for (const enabled of [true, false]) {
      write(source, fixture([marker(enabled)]));
      const exported = result({prefab: source});
      check(read(exported.json_path).root.object.followGlobalUIAlpha === enabled, 'DX node uses the component enabled state');
      const nodeAlpha = readBinary(exported, 'AlphaSource').root.object.followGlobalUIAlpha;
      check(nodeAlpha === enabled || nodeAlpha === Number(enabled),
        'DX binary preserves the node alpha flag');
      const nestedExport = result({prefab: instance});
      const instanceRoot = read(nestedExport.json_path).root;
      check(instanceRoot.object.followGlobalUIAlpha === false &&
        instanceRoot.children[0].object.followGlobalUIAlpha === enabled, 'DX synchronized instance inherits the source alpha flag');
      const nestedAlpha = readBinary(nestedExport, 'AlphaInstance').root.children[0].object.followGlobalUIAlpha;
      check(nestedAlpha === enabled || nestedAlpha === Number(enabled),
        'DX binary preserves the inherited alpha flag');
    }
  }
  dxOnDemandRegression(home, project, assets, compiler);
}

function dxOnDemandRegression(home, project, assets, compiler) {
  const prefab = path.join(assets, 'Samples', '按需导出.prefab');
  const usedMeta = path.join(assets, 'Fonts', '图片.png.meta');
  const unused = path.join(assets, 'Texture', '未引用.txt');
  const unusedMeta = unused + '.meta';
  const cacheDir = fs.mkdtempSync(path.join(home, '按需缓存-'));
  const run = () => result({prefab}, {cache_dir: cacheDir});
  function captureReads(callback) {
    const readFileSync = fs.readFileSync;
    const reads = new Set();
    fs.readFileSync = (filename, ...args) => {
      if (typeof filename === 'string' && filename.endsWith('.meta')) reads.add(filename);
      return readFileSync(filename, ...args);
    };
    try { return {result: callback(), reads}; }
    finally { fs.readFileSync = readFileSync; }
  }
  write(prefab, fixture([{__type__: 'cc.Sprite', _spriteFrame: {__uuid__: ids.sprite}}]));
  write(unused, 'unreferenced');
  write(unusedMeta, {uuid: '10000000-0000-4000-8000-000000000090', importer: 'text'});
  try {
    const cold = captureReads(run);
    check(cold.reads.has(unusedMeta) && cold.reads.has(usedMeta), 'DX builds the lightweight UUID inventory on first export');
    const warm = captureReads(run);
    check(!warm.reads.has(unusedMeta) && warm.reads.has(usedMeta), 'DX warm export reads referenced meta only');
    check(warm.result.json_sha256 === cold.result.json_sha256 && warm.result.binary_sha256 === cold.result.binary_sha256,
      'DX cold and warm export produce identical JSON and FlatBuffers');

    write(unusedMeta, {...read(unusedMeta), changed: true});
    check(captureReads(run).reads.has(unusedMeta), 'DX refreshes a changed source even when it is not referenced');
    check(!captureReads(run).reads.has(unusedMeta), 'DX reuses the updated inventory on the next save');

    const conflicting = path.join(assets, 'Texture', '重复.txt');
    write(conflicting, 'duplicate');
    write(conflicting + '.meta', {uuid: ids.sprite, importer: 'text'});
    try { fails(run, '资源 UUID 重复'); }
    finally { fs.unlinkSync(conflicting + '.meta'); fs.unlinkSync(conflicting); }
    check(run().binary_sha256 === warm.result.binary_sha256, 'DX drops a removed UUID conflict from the inventory');

    const meta = fs.readFileSync(usedMeta);
    const spawnSync = cp.spawnSync;
    cp.spawnSync = (executable, ...args) => {
      if (executable === compiler) write(usedMeta, Buffer.concat([meta, Buffer.from('\n')]));
      return spawnSync(executable, ...args);
    };
    try {
      fails(run, path.basename(usedMeta));
      check(hashBinary(warm.result.binary_path) === warm.result.binary_sha256, 'DX keeps the previous output if used metadata changes mid-export');
    } finally { cp.spawnSync = spawnSync; write(usedMeta, meta); }

    const cacheFile = fs.readdirSync(cacheDir).find(file => /^dx-meta-.*\.json$/.test(file));
    check(Boolean(cacheFile), 'DX publishes a reusable UUID inventory');
    write(path.join(cacheDir, cacheFile), '{invalid cache');
    check(captureReads(run).reads.has(unusedMeta), 'DX rebuilds a corrupted resource inventory');

    const profileFile = path.join(project, 'settings', 'creator-luacpp-support.json');
    const profile = fs.readFileSync(profileFile);
    write(profileFile, {...JSON.parse(profile.toString('utf8')), optimizePrefabSave: false});
    try { check(captureReads(run).reads.has(unusedMeta), 'DX respects the disabled on-demand export setting'); }
    finally { write(profileFile, profile); }
  } finally {
    fs.unlinkSync(unusedMeta);
    fs.unlinkSync(unused);
    fs.rmSync(cacheDir, {recursive: true, force: true});
  }

  function hashBinary(filename) { return crypto.createHash('sha256').update(fs.readFileSync(filename)).digest('hex'); }
}

function conflictRegression() {
  const c = setup('UUID 冲突工程'); resources(c); write(c.prefab, fixture()); result(c);
  const assets = path.join(c.project, 'assets'), duplicate = path.join(assets, '冲突副本.asset');
  const texture = path.join(assets, 'Fonts', '图片.png');
  const font = path.join(assets, 'Fonts', '字体.ttf');
  const nested = path.join(assets, 'Prefab', '嵌套.prefab'), nestedUuid = '20000000-0000-4000-8000-000000000001';
  const videoUuid = '20000000-0000-4000-8000-000000000002';
  const otherUuid = '20000000-0000-4000-8000-000000000003';
  const created = [];
  function asset(filename, meta, data = 'fixture') {
    write(filename, data); write(filename + '.meta', meta); created.push(filename, filename + '.meta');
  }
  function duplicateOf(uuid, body) {
    asset(duplicate, {uuid, importer: 'asset'});
    try {body();} finally {fs.unlinkSync(duplicate); fs.unlinkSync(duplicate + '.meta');}
  }
  function blocked(label, uuid, sources, context = '') {
    const files = [c.prefab, c.prefab + '.meta', c.json, c.binary,
      path.join(c.project, 'temp', 'timeCreatorfiles'), ...sources.flatMap(p => [p, p + '.meta'])];
    const before = files.map(p => [p, fs.readFileSync(p)]);
    let error = '';
    try {result(c);} catch (e) {error = e.message;}
    check(error.includes('资源 UUID 重复') && error.includes(uuid) && sources.every(p => error.includes(p)) && error.includes(context), label + ': ' + error);
    check(before.every(([p, bytes]) => fs.readFileSync(p).equals(bytes)), label + ' preserves prefab, metadata and previous outputs');
  }
  try {
    const baselineJson = fs.readFileSync(c.json), baselineBinary = fs.readFileSync(c.binary);
    const videos = ['GanFuYunZhou_M1.bk2', 'GanFuYunZhou_M1_SL.bk2', '第三个视频.bk2'].map(n => path.join(assets, 'Video', n));
    for (const video of videos) asset(video, {uuid: videoUuid, importer: 'asset'});
    asset(duplicate, {uuid: otherUuid, importer: 'asset', subMetas: {frame: {uuid: ids.sprite, importer: 'sprite-frame'}}});
    const ok = result(c);
    check(ok.ok && fs.readFileSync(c.json).equals(baselineJson) && fs.readFileSync(c.binary).equals(baselineBinary), 'unrelated main/sub UUID conflicts preserve JSON and binary parity');
    check(ok.warnings.some(w => w.includes(videoUuid) && videos.every(p => w.includes(p))) &&
      ok.warnings.some(w => w.includes(ids.sprite) && w.includes(texture) && w.includes(duplicate)), 'warnings include every unrelated conflicting source');
    write(c.prefab, fixture([{__type__: 'cc.Sprite', _spriteFrame: {__uuid__: ids.sprite}}]));
    blocked('referenced subresource conflict', ids.sprite, [texture, duplicate], '_spriteFrame');
    fs.unlinkSync(duplicate); fs.unlinkSync(duplicate + '.meta');

    write(c.prefab, fixture());
    duplicateOf(read(c.prefab + '.meta').uuid, () => blocked('root prefab conflict', read(c.prefab + '.meta').uuid, [c.prefab, duplicate]));
    write(c.prefab, fixture([{__type__: 'cc.Label', _N$string: 'font', _isSystemFontUsed: false, _N$file: {__uuid__: ids.font}}]));
    result(c);
    duplicateOf(ids.font, () => blocked('direct resource conflict', ids.font, [font, duplicate], '_N$file'));

    write(c.prefab, fixture([{__type__: 'cc.Sprite', _spriteFrame: {__uuid__: ids.sprite}}]));
    result(c);
    duplicateOf(ids.texture, () => blocked('subresource parent conflict', ids.texture, [texture, duplicate], '_spriteFrame'));
    write(c.prefab, fixture([{__type__: 'cc.Label', _N$string: 'font', _isSystemFontUsed: false, _N$file: {__uuid__: ids.bmfont}}]));
    result(c);
    duplicateOf(ids.texture, () => blocked('indirect bitmap font texture conflict', ids.texture, [texture, duplicate]));

    asset(nested, {uuid: nestedUuid, importer: 'prefab'}, fixture([{__type__: 'cc.Label', _N$string: 'nested font', _isSystemFontUsed: false, _N$file: {__uuid__: ids.font}}]));
    const parent = fixture(); parent[1]._children = [ref(3)];
    const nestedNode = {...fixture()[1], _name: '嵌套实例', _parent: ref(1), _prefab: ref(4)};
    delete nestedNode._components;
    parent.push(nestedNode, {__type__: 'cc.PrefabInfo', root: ref(3), asset: {__uuid__: nestedUuid}, fileId: 'nested'});
    write(c.prefab, parent); result(c);
    check(fs.readFileSync(c.json, 'utf8').includes('nested font'), 'nested prefab fixture exports its dependencies');
    duplicateOf(nestedUuid, () => blocked('nested prefab identity conflict', nestedUuid, [nested, duplicate]));
    duplicateOf(ids.font, () => blocked('nested prefab dependency conflict', ids.font, [font, duplicate], nested));

    write(c.prefab, fixture()); result(c);
    const parser = path.join(c.plugin, 'core', 'parser', 'ConvertFireToJson.js'), parserSource = fs.readFileSync(parser);
    // Simulate an original parser swallowing an AssetDB failure while still producing valid JSON.
    write(parser, parserSource.toString('utf8') + '\nconst realParse = module.exports; module.exports = (...args) => {' +
      'try { Editor.remote.assetdb.uuidToFspath(' + JSON.stringify(videoUuid) + '); } catch (_) {} return realParse(...args); };');
    try {blocked('swallowed resource conflict', videoUuid, videos);} finally {fs.writeFileSync(parser, parserSource);}
    const db = worker.createOfflineDb(c.project, '', defaults);
    try {db.record(videoUuid);} catch (_) {}
    check(worker.convert(c.project, c.prefab, defaults, '', db).warnings.some(w => w.includes(videoUuid)), 'shared database resets conflict usage for each conversion');
  } finally {
    for (const filename of created) if (fs.existsSync(filename)) fs.unlinkSync(filename);
  }
}
function read(filename) {return JSON.parse(fs.readFileSync(filename, 'utf8'));}
module.exports = {setup, fixture, resources, defaults, out};
