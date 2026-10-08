// Development-only. Run with Creator's ELECTRON_RUN_AS_NODE=1, not ordinary Node.
// Load the installed Inspector modules using Creator's own loader; capture Vue
// templates without mounting UI, invoking edit handlers or opening a project.
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const [resources, project, output] = process.argv.slice(2);
if (!resources || !project || !output || !process.versions.electron)
  throw new Error('Usage: CocosCreator.exe capture_inspector_order.js <resources> <project> <output.json> (ELECTRON_RUN_AS_NODE=1)');
const archive = path.join(resources, 'app.asar');
require(path.join(archive, 'editor-framework/lib/share/require.js'));
const registry = new Map(), sources = new Map();
let currentSource;
global.Editor = {UI: {}, T: s => s, remote: {Project: {path: project}}};
global.cc = {js: {mixin: Object.assign}};
global.Vue = {component(name, options) {
  if (!options) return registry.get(name)?.options;
  registry.set(name, {source: currentSource, options});
  return options;
}};
// The five project inspectors construct templates in created(), using only
// local text includes. No compiled/ready hook or editing method is invoked.
const Module = require('module'), originalLoad = Module._load;
Module._load = function(name, ...args) {
  return name === 'fire-path' ? path : originalLoad.call(this, name, ...args);
};
global.document = {location: {protocol: 'file:'}};
global.XMLHttpRequest = class {
  open(method, file) {
    const relative = path.relative(project, file);
    if (method !== 'GET' || relative.startsWith('..') || path.isAbsolute(relative))
      throw new Error('Only project-local template reads are allowed');
    this.file = file;
  }
  overrideMimeType() {}
  send() { this.responseText = fs.readFileSync(this.file, 'utf8'); }
};
function load(file, uri, created = false) {
  currentSource = uri;
  sources.set(uri, {sha256: crypto.createHash('sha256').update(fs.readFileSync(file)).digest('hex')});
  require(file);
  if (created) for (const entry of registry.values()) if (entry.source === uri && entry.options.created)
    entry.options.created.call({$options: entry.options});
}
const inspectorRoot = path.join(archive, 'editor/builtin/inspector');
function visit(dir) {
  for (const n of fs.readdirSync(dir).sort()) {
    const file = path.join(dir, n);
    if (fs.statSync(file).isDirectory()) visit(file);
    else if (n.endsWith('.ccc')) load(file, 'packages://inspector/' + path.relative(inspectorRoot, file).replace(/\\/g, '/').replace(/\.ccc$/, '.js'));
  }
}
visit(path.join(inspectorRoot, 'inspectors/comps'));
for (const name of ['node-section', 'blend', 'gray-material'])
  load(path.join(inspectorRoot, 'share', name + '.ccc'), 'packages://inspector/share/' + name + '.js');
for (const name of ['CCLuaBind', 'CCLuaRedpoint', 'CCClearFlag', 'CCPersistentUUID', 'CCBindPersistent']) {
  const relative = 'packages/creator-luacpp-support/inspector/' + name + '-inspector.js';
  load(path.join(project, relative), 'project://' + relative, true);
}
// Bindings to local view-model values (rather than target.*) in Widget's
// diagram, and Camera's manually drawn bitmasks. Order still comes from tags.
const localBindings = {
  topValue: ['top', 'isAbsoluteTop'], leftValue: ['left', 'isAbsoluteLeft'],
  rightValue: ['right', 'isAbsoluteRight'], bottomValue: ['bottom', 'isAbsoluteBottom'],
  horizontalCenterValue: ['horizontalCenter', 'isAbsoluteHorizontalCenter'],
  verticalCenterValue: ['verticalCenter', 'isAbsoluteVerticalCenter'],
};
function fields(name, visiting = new Set()) {
  if (visiting.has(name)) throw new Error('Recursive Inspector template: ' + name);
  const entry = registry.get(name);
  if (!entry) throw new Error('Missing Inspector template: ' + name);
  visiting = new Set(visiting).add(name);
  const result = [];
  const template = (entry.options.template || '').replace(/<!--[\s\S]*?-->/g, '');
  for (const match of template.matchAll(/<([\w-]+)\b([^>]*?)>/g)) {
    const [, tag, attrs] = match;
    if (registry.has(tag)) { result.push(...fields(tag, visiting)); continue; }
    if (/v-for\s*=\s*["']prop in target["']/.test(attrs)) result.push('$properties');
    const explicit = attrs.match(/(?:v-prop|v-value|:value|:target\.sync)\s*=\s*["']target\.([\w]+)/);
    if (explicit) result.push(explicit[1]);
    const local = attrs.match(/(?:v-value|:value)\s*=\s*["'](\w+)["']/);
    if (name === 'cc-widget' && localBindings[local?.[1]]) result.push(...localBindings[local[1]]);
    const manual = attrs.match(/\bname\s*=\s*["'](cullingMask|clearFlags|renderStages)["']/);
    if (manual) result.push(manual[1]);
  }
  return [...new Set(result)];
}
const inspectors = {};
for (const [uri, source] of sources) {
  const views = {};
  for (const [name, entry] of registry) if (entry.source === uri) {
    views[name] = {fields: fields(name), templateSha256: crypto.createHash('sha256').update(entry.options.template || '').digest('hex')};
  }
  inspectors[uri] = {...source, views};
}
const result = {creatorVersion: require(path.join(archive, 'package.json')).version, inspectors};
fs.writeFileSync(output, JSON.stringify(result, null, 2) + '\n');
console.log(`Captured ${registry.size} Inspector views from Creator ${result.creatorVersion}`);
