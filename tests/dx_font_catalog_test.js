'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');

const creator = process.argv[2] || process.env.PREFAB_PREVIEW_CCREATOR_TEST_DX_PROJECT ||
    'M:/jx3ue/JX3Client/Tools/CocosCreator/project_hd';
const root = fs.mkdtempSync(path.join(os.tmpdir(), 'dx-font-catalog-'));
const project = path.join(root, 'Tools/CocosCreator/project_hd');
const productUiRoot = path.join(root, 'JX3Native/ui');
const elem = path.join(productUiRoot, 'Scheme/Elem');
const fontIni = path.join(elem, 'Font.ini');
const colorTable = path.join(elem, 'Color.txt');
const request = path.join(root, 'request.json');
const worker = path.resolve(__dirname, '../tools/dx_font_catalog.js');

function write(file, content) {
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.writeFileSync(file, content);
}

function invoke(action, diskRevision, openReferences = [], includeReferences = true) {
    write(request, JSON.stringify({ project, productUiRoot, action, diskRevision, openReferences, includeReferences }));
    const result = spawnSync(process.execPath, [worker, request], { encoding: 'utf8' });
    assert.ifError(result.error);
    assert.equal(result.stderr, '');
    assert.ok(result.stdout, `no font worker response (exit ${result.status})`);
    const response = JSON.parse(result.stdout);
    assert.equal(result.status, response.ok ? 0 : 1);
    return response;
}

try {
    const installed = path.join(path.dirname(process.execPath), 'node_modules/npm/node_modules/iconv-lite');
    let iconv;
    try { iconv = require('iconv-lite'); }
    catch { iconv = require(installed); }
    const profile = JSON.stringify({ version: '2.4.9' });
    write(path.join(project, 'project.json'), profile);
    write(path.join(project, '../engine/package.json'), profile);
    fs.symlinkSync(path.resolve(creator, 'packages'), path.join(project, 'packages'), 'junction');
    fs.mkdirSync(path.join(productUiRoot, 'Fonts'), { recursive: true });
    write(fontIni, iconv.encode('; 字体测试\r\n[Meta]\r\nNextId=10\r\n[0]\r\nName=正文\r\nFontID=0\r\nColor=white\r\nFontScale=0\r\n', 'gb18030'));
    write(path.join(elem, 'fontlist.ini'), '[0]\nName=Caption\nFile=Fonts/Caption.ttf\nSize=24\n');
    write(colorTable, 'name\tr\tg\tb\r\nwhite\t255\t255\t255\r\nblack\t0\t0\t0\r\nred\t255\t0\t0\r\n');
    write(path.join(project, 'assets/Prefab/Test.prefab'), JSON.stringify([
        { __type__: 'cc.LabelExt', fontSchemeId: 0, fontSchemeColorName: 'white' },
        { __type__: 'cc.Toggle', checkedNormalFontSchemeId: 0 },
    ]));
    write(path.join(productUiRoot, 'Lua/example.lua'), 'local c = GetColorByName("red")\n');

    const initial = invoke();
    assert.equal(initial.ok, true, initial.error);
    assert.equal(initial.catalog.schemes[0].name, '正文');
    assert.equal(initial.catalog.schemes[0].scale, 0);
    assert.equal(initial.references.schemes['0'].count, 2);
    assert.deepEqual(initial.references.schemes['0'].paths, [path.join('assets', 'Prefab', 'Test.prefab')]);
    assert.deepEqual(initial.references.colors.red.paths, [path.join('Lua', 'example.lua') + ':1']);
    const browse = invoke(undefined, undefined, [], false);
    assert.equal(browse.ok, true, browse.error);
    assert.deepEqual(browse.catalog, initial.catalog);
    assert.equal(browse.diskRevision, initial.diskRevision);
    assert.equal(browse.references, undefined);

    const removeScheme = { collection: 'schemes', action: 'remove', key: 0 };
    assert.match(invoke(removeScheme, initial.diskRevision).error, /仍被制作预制引用/);
    assert.match(invoke(removeScheme, browse.diskRevision, [], false).error, /仍被制作预制引用/);
    const removeRed = { collection: 'colors', action: 'remove', key: 2 };
    assert.match(invoke(removeRed, initial.diskRevision).error, /仍被已扫描.*引用/);
    const renameWhite = { collection: 'colors', action: 'update', key: 0, patch: { name: 'paper' } };
    assert.match(invoke(renameWhite, initial.diskRevision).error, /仍被引用/);

    const copy = invoke({ collection: 'schemes', action: 'create', value: {
        ...initial.catalog.schemes[0], name: '正文副本', scale: 1.25,
    } }, initial.diskRevision);
    assert.equal(copy.ok, true, copy.error);
    assert.equal(copy.selected, 10);
    assert.match(iconv.decode(fs.readFileSync(fontIni), 'gb18030'), /\[10\]\r\nName=正文副本/);
    assert.match(invoke(removeScheme, initial.diskRevision).error, /磁盘配置已变化/);

    const edit = invoke({ collection: 'schemes', action: 'update', key: 10, patch: { scale: 1.5 } }, copy.diskRevision);
    assert.equal(edit.ok, true, edit.error);
    assert.equal(edit.catalog.schemes.find((scheme) => scheme.id === 10).scale, 1.5);
    const validIni = fs.readFileSync(fontIni);
    for (const scale of [0, -0.5, Infinity, '2']) {
        const invalid = invoke({ collection: 'schemes', action: 'update', key: 10, patch: { scale } }, edit.diskRevision);
        assert.equal(invalid.ok, false);
        assert.match(invalid.error, /字体缩放必须为有限正数/);
        assert.deepEqual(fs.readFileSync(fontIni), validIni);
    }
    const removeCopy = { ...removeScheme, key: 10 };
    assert.match(invoke(removeCopy, edit.diskRevision, [{ id: 10 }]).error, /仍被制作预制引用/);
    const removed = invoke(removeCopy, edit.diskRevision);
    assert.equal(removed.ok, true, removed.error);
    assert.equal(removed.catalog.nextSchemeId, 11);
    assert.match(iconv.decode(fs.readFileSync(fontIni), 'gb18030'), /^; 字体测试\r\n/);

    const newColor = invoke({ collection: 'colors', action: 'create', value: { name: '珍珠白', rgb: [220, 218, 215] } }, removed.diskRevision);
    assert.equal(newColor.ok, true, newColor.error);
    assert.match(fs.readFileSync(colorTable, 'utf8'), /珍珠白\t220\t218\t215/);
    const newRgb = invoke({ collection: 'colors', action: 'update', key: newColor.selected,
        patch: { rgb: [224, 219, 211] } }, newColor.diskRevision);
    assert.equal(newRgb.ok, true, newRgb.error);
    assert.deepEqual(newRgb.catalog.colors[newColor.selected].rgb, [224, 219, 211]);
    const removedColor = invoke({ collection: 'colors', action: 'remove', key: newColor.selected }, newRgb.diskRevision);
    assert.equal(removedColor.ok, true, removedColor.error);
    assert.equal(removedColor.catalog.colors.some(({ name }) => name === '珍珠白'), false);
    console.log('DX font catalog writes, original encodings, revisions and references passed');
} finally {
    fs.rmSync(root, { recursive: true, force: true });
}
