// Test-only Creator package. Installed only in the isolated restored project.
'use strict';
const fs = require('fs');
const electron = require('electron');
let timeout;
module.exports = {
  load() {
    const request = JSON.parse(fs.readFileSync(process.env.GPU_REPLAY_REQUEST, 'utf8'));
    const report = value => fs.writeFileSync(request.result, JSON.stringify(value, null, 2));
    const finish = (code, value) => {
      clearTimeout(timeout); report(value); electron.app.exit(code);
    };
    report({stage: 'controller-loaded', versions: process.versions});
    // The helper must not take over the user's desktop during batch checks.
    electron.app.on('browser-window-created', (_, window) => window.hide());
    timeout = setTimeout(() => finish(2, {stage: 'timeout'}), 120000);
    let attempts = 0;
    const attempt = () => {
      const loaded = Editor.assetdb && Editor.assetdb.uuidToUrl && Editor.assetdb.uuidToUrl(request.prefabUuid);
      if (!loaded) { setTimeout(attempt, 2000); return; }
      report({stage: 'rendering', asset: loaded, attempt: ++attempts});
      Editor.Scene.callSceneScript('prefab-png-exporter', 'render-prefab-to-raw', request, (error, result) => {
        if (error) {
          if (attempts < 3) {
            report({stage: 'waiting-scene', error: String(error)});
            setTimeout(attempt, 10000); return;
          }
          finish(1, {stage: 'failed', error: String(error), result}); return;
        }
        try {
          if (!result || !result.ok || (result.missingAssets || []).length)
            throw new Error('Creator did not produce a complete result');
          const {encodeRgbaPng} = require('../prefab-png-exporter/png-encoder');
          fs.writeFileSync(request.outputPng, encodeRgbaPng(request.width, request.height, fs.readFileSync(request.rawPath)));
          finish(0, {stage: 'complete', versions: process.versions, result});
        } catch (error) {
          finish(1, {stage: 'encode-failed', error: String(error), result});
        }
      });
    };
    setTimeout(attempt, 20000);
  },
  unload() { if (timeout) clearTimeout(timeout); }
};
