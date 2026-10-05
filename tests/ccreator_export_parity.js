'use strict';
// Compare production offline conversion with the normalized original-exporter snapshots.
const fs = require('fs'), path = require('path'), os = require('os'), cp = require('child_process');
const worker = require('../tools/ccreator_export');
const options = {};
for (let i = 2; i < process.argv.length; i += 2) options[process.argv[i].replace(/^--/, '')] = process.argv[i + 1];
if (!options.project || !options.reference) throw Error('Usage: node tests/ccreator_export_parity.js --project <Creator project> --reference <normalized original snapshots> [--output <report directory>]');
const project = path.resolve(options.project), reference = path.resolve(options.reference);
const out = path.resolve(options.output || path.join(__dirname, 'out', 'ccreator_parity'));
const staging = fs.mkdtempSync(path.join(os.tmpdir(), 'ccreator-parity-'));
const defaults = JSON.parse(/R"COMPS\((.*?)\)COMPS"/s.exec(fs.readFileSync(path.join(__dirname, '..', 'gui_imgui', 'inspector_schema_data.h'), 'utf8'))[1]);
const resources = options.resources || 'C:\\ProgramData\\cocos\\editors\\Creator\\2.4.9\\resources';
const db = worker.createOfflineDb(project, resources, defaults);
const compiler = path.join(project, 'packages', 'creator-luacpp-support', 'bin', 'flatc.exe');
const schema = path.join(project, 'packages', 'creator-luacpp-support', 'CreatorReader.fbs');
function collect(dir) {
  let files = [];
  for (const e of fs.readdirSync(dir, {withFileTypes: true})) {
    const p = path.join(dir, e.name); if (e.isDirectory()) files.push(...collect(p)); else if (e.name.endsWith('.prefab')) files.push(p);
  }
  return files;
}
const expectedFailures = new Set(['HurtStatistics/PanelStatisticBall', 'Loading/PanelDownload', 'MainCity/ActionBar/WidgetActionBarBtnPartner', 'MainCity/PanelMainCityNew', 'MainCity/WidgetQuickUseSkill']);
// Confirm missing UUIDs independently against actual source/meta files, rather than treating any exporter error as expected.
const sourceUuids = new Set(), visited = new Set();
function sourceIndex(dir) {
  if (!fs.existsSync(dir)) return;
  const real = fs.realpathSync(dir); if (visited.has(real)) return; visited.add(real);
  for (const e of fs.readdirSync(dir, {withFileTypes: true})) {
    const p = path.join(dir, e.name);
    if (e.isDirectory() || (e.isSymbolicLink() && fs.statSync(p).isDirectory())) sourceIndex(p);
    else if (e.name.endsWith('.meta') && fs.existsSync(p.slice(0, -5))) {
      const meta = JSON.parse(fs.readFileSync(p, 'utf8')); if (meta.uuid) sourceUuids.add(meta.uuid);
      for (const sub of Object.values(meta.subMetas || {})) if (sub.uuid) sourceUuids.add(sub.uuid);
    }
  }
}
sourceIndex(path.join(resources, 'static', 'default-assets')); sourceIndex(path.join(project, 'temp', 'internal')); sourceIndex(path.join(project, 'assets'));
const cases = [], failures = [], types = new Set();
for (const prefab of collect(path.join(project, 'assets', 'Prefab'))) {
  const relative = path.relative(path.join(project, 'assets'), prefab), sample = relative.slice('Prefab'.length + 1).replace(/\.prefab$/, '').split(path.sep).join('/');
  const test = {sample};
  for (const o of JSON.parse(fs.readFileSync(prefab, 'utf8'))) if (o.__type__) types.add(o.__type__);
  try {
    const result = worker.convert(project, prefab, defaults, resources, db);
    const goldenJson = path.join(reference, 'json', relative + '.json'), goldenBinary = path.join(reference, 'binary', relative + '.ccreator');
    test.json_byte_equal = fs.existsSync(goldenJson) && fs.readFileSync(goldenJson, 'utf8') === result.json;
    if (!test.json_byte_equal) throw Error('JSON does not match reference snapshot');
    const dir = path.join(staging, path.dirname(relative)); fs.mkdirSync(dir, {recursive: true});
    const source = path.join(dir, path.basename(prefab) + '.json'); fs.writeFileSync(source, result.json);
    const compiled = cp.spawnSync(compiler, ['-b', '-o', dir, schema, source], {encoding: 'utf8', windowsHide: true, timeout: 10000});
    if (compiled.status !== 0) throw Error('flatc failed: ' + (compiled.stdout || compiled.stderr || String(compiled.error)));
    const binary = path.join(dir, path.basename(prefab) + '.ccreator');
    test.binary_byte_equal = fs.existsSync(goldenBinary) && fs.readFileSync(goldenBinary).equals(fs.readFileSync(binary));
    if (!test.binary_byte_equal) throw Error('Binary does not match reference snapshot');
    test.ok = true;
  } catch (e) {
    test.error = e.message;
    const missingUuid = /UUID：([^；\s]+)/.exec(e.message);
    test.expected_source_error = (missingUuid && !sourceUuids.has(missingUuid[1])) || (expectedFailures.has(sample) && /Content/.test(e.message));
    test.expected_source_error = !!test.expected_source_error;
    if (!test.expected_source_error) failures.push(test);
    if (!test.expected_source_error) console.log(JSON.stringify({unexpected_case: sample, error: e.message}));
  }
  cases.push(test);
  if (cases.length % 500 === 0) console.log(JSON.stringify({progress: cases.length,unexpected_failures: failures.length}));
}
const summary = {prefabs: cases.length, serialized_types: types.size, json_byte_exact: cases.filter(c => c.json_byte_equal).length,
  binary_byte_exact: cases.filter(c => c.binary_byte_equal).length, expected_source_errors: cases.filter(c => c.expected_source_error).length,
  unexpected_failures: failures.length, generated_directory: staging};
fs.mkdirSync(out, {recursive: true}); fs.writeFileSync(path.join(out, 'report.json'), JSON.stringify({summary, cases}, null, 2));
console.log(JSON.stringify({summary, first_failures: failures.slice(0, 8), report: path.join(out, 'report.json')}));
process.exitCode = failures.length ? 1 : 0;
