// Runs the unchanged production API functions inside real Creator 2.4.9.
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const child = require('child_process');
const {app} = require('electron');

module.exports = {
    load() {
        Editor.Builder.on('build-start', async () => {
            const project = Editor.Project.path;
            const config = JSON.parse(fs.readFileSync(path.join(project, 'refresh-oracle.json'), 'utf8'));
            const report = {snapshots: {}, errors: [], creatorVersion: '2.4.9'};
            const snapshot = () => {
                const files = {};
                function visit(dir, relative) {
                    for (const name of fs.readdirSync(dir).sort()) {
                        const file = path.join(dir, name), rel = relative + name;
                        if (fs.statSync(file).isDirectory()) visit(file, rel + '/');
                        else if (name.endsWith('.meta') || name.endsWith('.json')) files[rel] = fs.readFileSync(file, 'utf8');
                    }
                }
                visit(path.join(project, 'assets'), '');
                return files;
            };
            try {
                report.snapshots.startup = snapshot();
                let resolveIndex, rejectIndex;
                const indexDone = new Promise((resolve, reject) => { resolveIndex = resolve; rejectIndex = reject; });
                const wrappedChild = Object.assign({}, child, {
                    execFile(exe, args, options, callback) {
                        return child.execFile(exe, args, options, (error, stdout, stderr) => {
                            if (callback) callback(error, stdout, stderr);
                            if (error) rejectIndex(error); else resolveIndex();
                        });
                    },
                });
                const exported = {exports: {}};
                vm.runInNewContext(fs.readFileSync(path.join(project, 'oracle-api.js'), 'utf8'), {
                    module: exported, Editor, process, console,
                    require(name) {
                        if (name === './core/Project') return {}; // Not used by refresh/export.
                        if (name === './core/Constants') return {PROJECT_PATH: project};
                        if (name === 'child_process') return wrappedChild;
                        return require(name);
                    },
                }, {filename: 'production-API.js'});
                const API = exported.exports;
                if (config.mode === 'refresh') {
                    // Preserve the real AssetDB query and original callbacks. Wait for
                    // both callbacks before invoking the original mapping function.
                    const original = Editor.assetdb.queryAssets;
                    await new Promise((resolve, reject) => {
                        let remaining = 2;
                        Editor.assetdb.queryAssets = function(pattern, type, callback) {
                            original.call(Editor.assetdb, pattern, type, (error, results) => {
                                try {
                                    if (error) throw error;
                                    callback(error, results);
                                    if (!--remaining) resolve();
                                } catch (failure) { reject(failure); }
                            });
                        };
                        API.RefreshAltas();
                    }).then(() => { Editor.assetdb.queryAssets = original; }, error => {
                        Editor.assetdb.queryAssets = original; throw error;
                    });
                    API.SpriteNameToFile();
                    await indexDone;
                    for (const root of ['UIAtlas', 'UIAtlas2']) {
                        if (!fs.existsSync(path.join(project, 'assets', root))) continue;
                        await new Promise((resolve, reject) => Editor.assetdb.refresh('db://assets/' + root,
                            error => error ? reject(error) : resolve()));
                    }
                    report.index = fs.readFileSync(config.index, 'utf8');
                }
                // Synthetic legacy META cases exercise the original JSON function
                // outside assets, so Creator does not normalize them beforehand.
                for (const file of config.export_cases || []) API.RefreshAtlasAsset(file);
                report.snapshots.final = snapshot();
                fs.writeFileSync(path.join(project, 'oracle-report.json'), JSON.stringify(report, null, 2));
                Editor.log('META_ORACLE_COMPLETE');
                app.exit(0);
            } catch (error) {
                report.fatal = error.stack;
                fs.writeFileSync(path.join(project, 'oracle-report.json'), JSON.stringify(report, null, 2));
                app.exit(2);
            }
        });
    },
    unload() {},
};
