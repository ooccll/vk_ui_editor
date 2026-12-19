'use strict';

const fs = require('node:fs');
const path = require('node:path');
const Module = require('node:module');

function scanReferences(extension, project) {
    // The Creator package keeps its reference scanners behind its main-process message.
    // Loading the package does not start the editor or perform any writes.
    const previous = global.Editor;
    global.Editor = { Project: { path: project } };
    try {
        const { messages } = require(path.join(extension, 'main.js'));
        let result;
        messages.load({ reply(error, snapshot) {
            if (error) throw Error(error);
            result = [...snapshot.references, ...snapshot.colorReferences];
        } });
        return result;
    } finally {
        if (previous === undefined) delete global.Editor;
        else global.Editor = previous;
    }
}

function summaries(references, colorKey) {
    const schemes = Object.create(null);
    const colors = Object.create(null);
    for (const reference of references) {
        const rows = reference.name ? colors : schemes;
        const key = reference.name ? colorKey(reference.name) : reference.id;
        const row = rows[key] || (rows[key] = { count: 0, paths: new Set() });
        ++row.count;
        row.paths.add(reference.prefab || `${reference.source}:${reference.line}`);
    }
    for (const row of [...Object.values(schemes), ...Object.values(colors)]) row.paths = [...row.paths].sort();
    return { schemes, colors };
}

function run(input) {
    const project = fs.realpathSync(input.project);
    const extension = path.join(project, 'packages', 'font-scheme-editor');
    const tablesFile = require.resolve(path.join(extension, 'lib', 'tables.js'));
    const originalRequire = Module.prototype.require;
    Module.prototype.require = function(name) {
        if (name !== 'iconv-lite' || this.filename !== tablesFile) return originalRequire.call(this, name);
        try { return originalRequire.call(this, name); }
        catch (error) {
            if (error.code !== 'MODULE_NOT_FOUND') throw error;
            return originalRequire.call(this, path.join(path.dirname(process.execPath), 'node_modules/npm/node_modules/iconv-lite'));
        }
    };
    try {
        const tables = require(tablesFile);
        const { CatalogStore } = require(path.join(extension, 'lib', 'catalog-store.js'));
        const { colorKey } = require(path.join(extension, 'lib', 'catalog.js'));
        const { publishBatch } = require(path.join(extension, 'lib', 'publication.js'));
        const source = tables.projectFile(project);
        const root = fs.realpathSync(path.resolve(path.dirname(source), '..', '..'));
        if (path.relative(root, fs.realpathSync(input.productUiRoot)) !== '')
            throw Error('Cocos 字体制作配置与当前工程的预览资源目录不一致');
        let group = tables.readProject(project);
        if (input.action && input.diskRevision !== group.revision)
            throw Error('磁盘配置已变化，请重新载入后修改');
        const action = input.action;
        if (action?.collection === 'schemes' && ['create', 'update'].includes(action.action)) {
            const previous = group.catalog.schemes.find((scheme) => scheme.id === action.key);
            const draft = action.action === 'create' ? action.value : { ...previous, ...action.patch };
            const scale = action.action === 'update' && action.unset?.includes('scale') ? undefined : draft?.scale;
            if (scale !== undefined && (!Number.isFinite(scale) || scale <= 0))
                throw Error('字体缩放必须为有限正数');
        }
        const includeReferences = Boolean(action) || input.includeReferences !== false;
        const references = includeReferences ? scanReferences(extension, project) : null;
        let selected;
        if (action) {
            const store = new CatalogStore(group.catalog, group.revision);
            selected = store.change({ ...action, revision: 0 }, [...references, ...(input.openReferences || [])]);
            const entries = tables.prepareWrite(group, store.catalog);
            if (tables.readGroup(source).revision !== group.revision)
                throw Error('磁盘配置已变化，请重新载入后修改');
            publishBatch(entries);
            group = tables.readProject(project);
        }
        const result = { ok: true, source, diskRevision: group.revision, catalog: group.catalog, selected };
        if (references) result.references = summaries(references, colorKey);
        return result;
    } finally {
        Module.prototype.require = originalRequire;
    }
}

if (require.main === module) {
    try {
        process.stdout.write(JSON.stringify(run(JSON.parse(fs.readFileSync(process.argv[2], 'utf8')))));
    } catch (error) {
        process.stdout.write(JSON.stringify({ ok: false, error: error.message }));
        process.exitCode = 1;
    }
}
module.exports = { run };
