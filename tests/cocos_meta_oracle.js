// Installed only into an isolated Creator project by cocos_meta_parity.py.
// Execute the real Creator asset database/importers after normal startup import.
'use strict';
const fs = require('fs');
const path = require('path');
const {app} = require('electron');

module.exports = {
    load() {
        Editor.Builder.on('build-start', async () => {
            const project = Editor.Project.path;
            const assets = path.join(project, 'assets');
            const report = {creatorVersion: '2.4.9', snapshots: {}, errors: []};
            function target(relative) {
                const p = path.resolve(assets, relative);
                if (!p.startsWith(assets + path.sep)) throw Error('Outside isolated assets: ' + relative);
                return p;
            }
            function snapshot(label) {
                const files = {};
                function visit(dir) {
                    for (const name of fs.readdirSync(dir)) {
                        const p = path.join(dir, name);
                        if (fs.lstatSync(p).isSymbolicLink()) throw Error('Oracle assets must not contain links');
                        if (fs.statSync(p).isDirectory()) visit(p);
                        else if (name.endsWith('.meta')) {
                            const text = fs.readFileSync(p, 'utf8');
                            try { files[path.relative(assets, p).replace(/\\/g, '/')] = JSON.parse(text); }
                            catch (_) { files[path.relative(assets, p).replace(/\\/g, '/')] = {invalidText: text}; }
                        }
                    }
                }
                visit(assets);
                report.snapshots[label] = files;
            }
            try {
                snapshot('startup');
                const actions = JSON.parse(fs.readFileSync(path.join(project, 'oracle-actions.json'), 'utf8'));
                for (const action of actions) {
                    if (action.dbMove) await new Promise((resolve, reject) => {
                        Editor.assetdb.move('db://assets/' + action.dbMove[0], 'db://assets/' + action.dbMove[1], error => error ? reject(error) : resolve());
                    });
                    for (const [from, to] of action.copy || []) fs.copyFileSync(target(from), target(to));
                    for (const relative of action.remove || []) fs.unlinkSync(target(relative));
                    for (const [relative, value] of Object.entries(action.write || {})) {
                        fs.mkdirSync(path.dirname(target(relative)), {recursive: true});
                        fs.writeFileSync(target(relative), typeof value === 'string' ? value : JSON.stringify(value, null, 2));
                    }
                    for (const [from, to] of action.move || []) fs.renameSync(target(from), target(to));
                    for (const relative of action.touch || []) fs.utimesSync(target(relative), new Date(), new Date());
                    if (action.refresh) await new Promise(resolve => {
                        Editor.assetdb.refresh('db://assets/' + action.refresh, error => {
                            if (error) report.errors.push({label: action.label, error: String(error)});
                            resolve();
                        });
                    });
                    snapshot(action.label);
                }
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
