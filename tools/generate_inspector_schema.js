// Development-only: extract declarative property metadata from the project's Creator engine.
const fs = require('fs');
const path = require('path');
const acorn = require('../gui_imgui/build/inspector_tools/node_modules/acorn');
const componentMetadata = require('./inspector_component_metadata');
const positional = [], options = {};
for (let i = 2; i < process.argv.length; ++i) {
  const arg = process.argv[i];
  if (arg === '--creator-resources' || arg === '--output' || arg === '--order-output' || arg === '--order-audit') {
    if (!process.argv[i + 1]) throw new Error(`Missing value for ${arg}`);
    options[arg] = process.argv[++i];
  } else if (arg.startsWith('--')) throw new Error(`Unknown option: ${arg}`);
  else positional.push(arg);
}
const [engine, project] = positional;
if (!engine) throw new Error('Usage: node tools/generate_inspector_schema.js <engine> [project] [--creator-resources <resources>] [--output <header>] [--order-output <header>] [--order-audit <json>]');
const env = {
  'cc.Vec2.ZERO': {__type__: 'cc.Vec2', x: 0, y: 0},
  'cc.Color.WHITE': {__type__: 'cc.Color', r: 255, g: 255, b: 255, a: 255},
  'cc.Color.BLACK': {__type__: 'cc.Color', r: 0, g: 0, b: 0, a: 255},
  'cc.Color.TRANSPARENT': {__type__: 'cc.Color', r: 0, g: 0, b: 0, a: 0},
  'cc.TextAlignment': {LEFT: 0, CENTER: 1, RIGHT: 2},
  'cc.VerticalTextAlignment': {TOP: 0, CENTER: 1, BOTTOM: 2},
  'WidgetManager.AlignMode': {ONCE: 0, ON_WINDOW_RESIZE: 1, ALWAYS: 2},
  'WidgetManager._AlignFlags': {TOP: 1, MID: 2, BOT: 4, LEFT: 8, CENTER: 16, RIGHT: 32},
  'cc.macro.BlendFactor': {ZERO: 0, ONE: 1, SRC_COLOR: 768, ONE_MINUS_SRC_COLOR: 769,
    SRC_ALPHA: 770, ONE_MINUS_SRC_ALPHA: 771, DST_ALPHA: 772, ONE_MINUS_DST_ALPHA: 773,
    DST_COLOR: 774, ONE_MINUS_DST_COLOR: 775, SRC_ALPHA_SATURATE: 776},
};
const moduleValues = new Map();
function name(n) {
  if (!n) return '';
  if (n.type === 'Identifier') return n.name;
  if (n.type === 'Literal') return String(n.value);
  if (n.type === 'MemberExpression') return name(n.object) + '.' + name(n.property);
  return '';
}
function walk(n, fn) {
  if (!n || typeof n !== 'object') return;
  if (n.type) fn(n);
  for (const v of Object.values(n)) {
    if (Array.isArray(v)) v.forEach(x => walk(x, fn));
    else if (v && typeof v === 'object') walk(v, fn);
  }
}
function props(n, unit) {
  // ParticleSystem declares its cc.Class property table as a module-level object.
  if (n?.type === 'Identifier' && unit) {
    for (const statement of unit.ast.body) {
      if (statement.type !== 'VariableDeclaration') continue;
      const decl = statement.declarations.find(d => d.id.name === n.name);
      if (decl) return props(decl.init);
    }
  }
  if (n?.type === 'LogicalExpression') return props(n.right);
  const out = {};
  if (n?.type === 'ObjectExpression')
    for (const p of n.properties) if (p.type === 'Property') out[name(p.key)] = p.value;
  return out;
}
function value(n, vars) {
  if (!n) return undefined;
  if (n.type === 'Literal') return n.value;
  if (n.type === 'Identifier' || n.type === 'MemberExpression') {
    const found = vars[name(n)] ?? env[name(n)];
    if (found !== undefined) return found;
    if (n.type === 'MemberExpression') {
      const object = value(n.object, vars), key = name(n.property);
      if (object && typeof object === 'object' && Object.hasOwn(object, key)) return object[key];
    }
    return undefined;
  }
  if (n.type === 'ArrayExpression') return n.elements.map(x => value(x, vars));
  if (n.type === 'ObjectExpression') {
    const out = {};
    for (const [k, v] of Object.entries(props(n))) {
      const x = value(v, vars); if (x !== undefined) out[k] = x;
    }
    return out;
  }
  if (n.type === 'AssignmentExpression') return value(n.right, vars);
  if (n.type === 'LogicalExpression') return value(n.right, vars);
  if (n.type === 'UnaryExpression') {
    const x = value(n.argument, vars);
    if (n.operator === '!') return !x;
    if (typeof x !== 'number') return undefined;
    return n.operator === '-' ? -x : n.operator === '~' ? ~x : x;
  }
  if (n.type === 'BinaryExpression') {
    const a = value(n.left, vars), b = value(n.right, vars);
    if (n.operator === '+' && typeof a === 'string' && typeof b === 'string') return a + b;
    if (typeof a !== 'number' || typeof b !== 'number') return undefined;
    return ({'|': () => a | b, '&': () => a & b, '<<': () => a << b,
      '+': () => a + b, '-': () => a - b, '*': () => a * b, '/': () => a / b})[n.operator]?.();
  }
  if (n.type === 'CallExpression' && ['cc.Enum', 'Enum'].includes(name(n.callee))) {
    const out = value(n.arguments[0], vars) || {}; let prev = -1;
    for (const k of Object.keys(out)) { if (out[k] === -1) out[k] = prev + 1; prev = out[k]; }
    return out;
  }
  if (n.type === 'CallExpression' && name(n.callee) === 'require') {
    const module = value(n.arguments[0], vars);
    if (vars.$file && typeof module === 'string') {
      const target = path.resolve(path.dirname(vars.$file), module);
      const exported = moduleValues.get(target) || moduleValues.get(target + '.js');
      if (exported !== undefined) return exported;
    }
    return {$require: module};
  }
  if (n.type === 'NewExpression' || (n.type === 'CallExpression' && ['cc.v2', 'cc.v3', 'cc.size', 'cc.color', 'cc.rect'].includes(name(n.callee)))) {
    const t = ({'cc.v2': 'cc.Vec2', 'cc.v3': 'cc.Vec3', 'cc.size': 'cc.Size', 'cc.color': 'cc.Color', 'cc.rect': 'cc.Rect'})[name(n.callee)] || name(n.callee);
    const a = n.arguments.map(x => value(x, vars));
    const keys = {'cc.Vec2': ['x', 'y'], 'cc.Vec3': ['x', 'y', 'z'], 'cc.Size': ['width', 'height'],
      'cc.Color': ['r', 'g', 'b', 'a'], 'cc.Rect': ['x', 'y', 'width', 'height']}[t];
    if (!Array.isArray(keys)) return undefined;
    const o = {__type__: t}; keys.forEach((k, i) => o[k] = a[i] ?? (t === 'cc.Color' ? 255 : 0));
    return o;
  }
}
// Read source as data: editor localization refers to Editor globals and must not be executed.
function localization(source) {
  const ast = acorn.parse(source, {ecmaVersion: 'latest'}), vars = {};
  let exported;
  for (const n of ast.body) {
    if (n.type === 'VariableDeclaration') for (const d of n.declarations)
      if (d.id.type === 'Identifier') vars[d.id.name] = value(d.init, vars);
    if (n.type === 'ExpressionStatement' && n.expression.type === 'AssignmentExpression' &&
        name(n.expression.left) === 'module.exports') exported = value(n.expression.right, vars);
  }
  return exported || Object.values(vars).find(v => v && (v.INSPECTOR || v.COMPONENT)) || {};
}
function readEditorLocalization(resources) {
  const relative = 'share/i18n/zh/localization.js';
  const loose = path.join(resources, 'app', relative);
  if (fs.existsSync(loose)) return fs.readFileSync(loose, 'utf8');
  const archive = path.join(resources, 'app.asar'), fd = fs.openSync(archive, 'r');
  try {
    const prefix = Buffer.alloc(16); fs.readSync(fd, prefix, 0, prefix.length, 0);
    const header = Buffer.alloc(prefix.readUInt32LE(12)); fs.readSync(fd, header, 0, header.length, 16);
    let entry = JSON.parse(header.toString('utf8'));
    for (const part of relative.split('/')) entry = entry.files[part];
    if (entry.unpacked) return fs.readFileSync(path.join(archive + '.unpacked', relative), 'utf8');
    const bytes = Buffer.alloc(entry.size);
    fs.readSync(fd, bytes, 0, bytes.length, 8 + prefix.readUInt32LE(4) + Number(entry.offset));
    return bytes.toString('utf8');
  } finally { fs.closeSync(fd); }
}
const engineLocalePath = path.join(engine, 'editor/i18n/zh/localization.js');
const engineLocale = fs.existsSync(engineLocalePath) ? localization(fs.readFileSync(engineLocalePath, 'utf8')) : {};
const editorLocale = options['--creator-resources'] ? localization(readEditorLocalization(options['--creator-resources'])) : {};
const missingTips = new Set();
function tooltip(raw) {
  if (typeof raw !== 'string' || !raw) return '';
  if (!raw.startsWith('i18n:')) return raw;
  const key = raw.slice(5);
  for (const dict of [engineLocale, editorLocale]) {
    const found = key.split('.').reduce((v, k) => v?.[k], dict);
    if (typeof found === 'string') return found;
  }
  missingTips.add(key); return '';
}
const extraTips = {};
function addTip(type, field, raw) {
  const tip = tooltip(raw);
  if (tip) (extraTips[type] ||= {})[field] = tip;
}
function files(root) {
  if (!fs.existsSync(root)) return [];
  return fs.readdirSync(root, {withFileTypes: true}).flatMap(e =>
    e.isDirectory() ? (['node_modules', '.git', 'external', 'test'].includes(e.name) ? [] : files(path.join(root, e.name))) :
      e.name.endsWith('.js') ? [path.join(root, e.name)] : []);
}
const units = [];
for (const f of [...files(path.join(engine, 'cocos2d')), ...files(path.join(engine, 'extensions')),
  ...(project ? files(path.join(project, 'assets', 'Script')) : [])]) {
  units.push(componentMetadata.readUnit(f, acorn, env));
}
for (let pass = 0; pass < 4; pass++) {
  for (const u of units) walk(u.ast, n => {
    if (n.type === 'ImportDeclaration') for (const spec of n.specifiers) {
      const target = path.resolve(path.dirname(u.file), n.source.value);
      const exported = moduleValues.get(target) || moduleValues.get(target + '.js');
      const v = spec.imported ? exported?.[spec.imported.name] : exported;
      if (v !== undefined) u.vars[spec.local.name] = v;
      if (spec.imported) for (const [key, constant] of Object.entries(env))
        if (key.startsWith('cc.' + spec.imported.name + '.')) u.vars[spec.local.name + key.slice(3 + spec.imported.name.length)] = constant;
    }
    if (n.type === 'VariableDeclarator' && n.id.type === 'Identifier') {
      const v = value(n.init, u.vars); if (v !== undefined) u.vars[n.id.name] = v;
    }
    if (n.type === 'AssignmentExpression') {
      const k = name(n.left), v = value(n.right, u.vars);
      if (k && v !== undefined) { u.vars[k] = v; if (k.startsWith('cc.')) env[k] = v; }
      if (k.startsWith('cc.') && v !== undefined) {
        const dot = k.lastIndexOf('.'), owner = u.vars[k.slice(0, dot)] || env[k.slice(0, dot)];
        if (owner && typeof owner === 'object' && !Array.isArray(owner) && !owner.$require) owner[k.slice(dot + 1)] = v;
      }
      if (k === 'module.exports' && v !== undefined && !v?.$require) moduleValues.set(path.resolve(u.file), v);
    }
  });
}
const classes = {};
const resolveType = componentMetadata.typeResolver(units, name, value);
for (const u of units) walk(u.ast, n => {
  if (n.type !== 'CallExpression' || name(n.callee) !== 'cc.Class') return;
  const c = props(n.arguments[0]), t = resolveType.className(n, u);
  if (!t || typeof t !== 'string') return;
  const raw = props(c.properties, u), fields = [], used = new Set();
  for (const [field, decl] of Object.entries(raw)) addTip(t, field, value(props(decl).tooltip, u.vars));
  for (const [publicName, decl] of Object.entries(raw)) {
    if (publicName.startsWith('_')) continue;
    const a = props(decl), getter = a.get;
    let key = publicName;
    if (getter) {
      const found = [];
      walk(getter.body, x => {
        if (x.type === 'MemberExpression' && x.object.type === 'ThisExpression' && name(x.property).startsWith('_'))
          found.push(name(x.property));
      });
      key = ['_' + publicName, '_N$' + publicName].find(k => found.includes(k)) ||
        found.find(k => Object.hasOwn(raw, k)) || found[0] || key;
      if (!found.length && !a.set) continue;
    }
    if (key === '_styleFlags' || key === '_alignFlags') key = '@' + publicName;
    if (a.notify && key === publicName) key = '_N$' + publicName;
    const storage = props(raw[key]), aliases = [];
    const alias = value(storage.formerlySerializedAs || a.formerlySerializedAs, u.vars);
    if (typeof alias === 'string') aliases.push(alias);
    const def = value(a.default || storage.default || (Object.keys(a).length ? undefined : decl), u.vars)
      ?? value(raw[key]?.type !== 'ObjectExpression' ? raw[key] : undefined, u.vars);
    let type = name(a.type || storage.type), enums = value(a.type || storage.type, u.vars);
    if (!enums || Array.isArray(enums) || typeof enums !== 'object' ||
        !Object.keys(enums).length || !Object.values(enums).every(v => typeof v === 'number')) enums = undefined;
    if (type && !type.startsWith('cc.') && !enums) type = type.replace(/^\[|\]$/g, '');
    if (enums?.$require) enums = undefined;
    if (type && !type.includes('.') && !['String', 'Number', 'Boolean', 'Object'].includes(type) && !enums) type = 'cc.' + type;
    if (a.type?.type === 'ArrayExpression') type = name(a.type.elements[0]);
    const declaredType = a.type?.type === 'ArrayExpression' ? a.type.elements[0] : a.type || storage.type;
    if (declaredType && !enums) type = resolveType(declaredType, u) || type;
    const item = {name: publicName, key, label: value(a.displayName, u.vars) || publicName.replace(/([a-z0-9])([A-Z])/g, '$1 $2').replace(/^./, s => s.toUpperCase())};
    const tip = tooltip(value(a.tooltip || storage.tooltip, u.vars));
    if (tip) item.tooltip = tip;
    if (type) item.type = type;
    if (def !== undefined) item.default = def;
    if (Array.isArray(def) || a.type?.type === 'ArrayExpression') item.array = true;
    if (enums && typeof enums === 'object' && !Array.isArray(enums)) item.enum = enums;
    if (aliases.length) item.aliases = aliases;
    if (value(a.multiline, u.vars)) item.multiline = true;
    if (getter && !a.set) item.readOnly = true;
    if (value(a.visible, u.vars) === false) item.hidden = true;
    for (const k of ['min', 'max', 'step']) { const v = value(a[k], u.vars); if (typeof v === 'number') item[k] = v; }
    const range = value(a.range, u.vars);
    if (Array.isArray(range)) { item.min = range[0]; item.max = range[1]; }
    fields.push(item); used.add(key);
  }
  // Serialized private properties without public accessors remain available to the fallback editor.
  for (const [k, d] of Object.entries(raw)) {
    if (!k.startsWith('_') || used.has(k)) continue;
    const a = props(d), alias = value(a.formerlySerializedAs, u.vars);
    if (alias) {
      const f = fields.find(x => x.name === k.replace(/^_N\$|^_/, ''));
      if (f && !f.aliases) f.aliases = [alias];
    }
  }
  const parent = resolveType(c.extends, u);
  classes[t] = {parent, fields};
});
const components = componentMetadata.build(units, classes, {name, props, value, walk, resolveType, tooltip});
if (options['--order-output'] || options['--order-audit']) {
  const displayOrder = require('./inspector_display_order');
  const result = displayOrder.build(units, classes, components, {name, props, value, walk, resolveType});
  if (options['--order-output']) displayOrder.write(options['--order-output'], result);
  if (options['--order-audit']) fs.writeFileSync(options['--order-audit'], JSON.stringify(result.audit, null, 2) + '\n');
}
// These properties are drawn by Creator's custom inspectors, rather than cc.Class metadata.
if (editorLocale.INSPECTOR) {
  for (const [field, key] of Object.entries({position: 'position', rotation: 'rotation', scale: 'scale',
    anchorPoint: 'anchor', contentSize: 'size', color: 'color', opacity: 'opacity', groupIndex: 'group',
    _name: 'name', _active: 'active'})) addTip('cc.Node', field, 'i18n:INSPECTOR.node.' + key);
  addTip('cc.Component', '_enabled', 'i18n:INSPECTOR.component.enabled');
  addTip('cc.Component', '@header', 'i18n:INSPECTOR.component.header');
}
for (const [field, key] of Object.entries({spriteFrame: 'sprite_frame', _srcBlendFactor: 'src_blend_factor',
  _dstBlendFactor: 'dst_blend_factor'})) addTip('cc.Sprite', field, 'i18n:COMPONENT.sprite.' + key);
for (const [field, key] of Object.entries({_normalMaterial: 'normal_material', _grayMaterial: 'gray_material'}))
  addTip('cc.Button', field, 'i18n:COMPONENT.button.' + key);
for (const field of ['target', 'component', 'handler', 'customEventData'])
  addTip('cc.ClickEvent', field, 'i18n:COMPONENT.button.click_event.' + field);
const output = JSON.stringify(classes);
fs.writeFileSync(options['--output'] || path.join(__dirname, '../gui_imgui/inspector_schema_data.h'),
  '// Generated by tools/generate_inspector_schema.js; declarative metadata, no engine execution.\n#pragma once\n' +
  'inline constexpr const char* kInspectorSchemaJson = R"SCHEMA(' + output + ')SCHEMA";\n' +
  'inline constexpr const char* kInspectorExtraTooltipsJson = R"TIPS(' + JSON.stringify(extraTips) + ')TIPS";\n' +
  'inline constexpr const char* kInspectorComponentsJson = R"COMPS(' + JSON.stringify(components) + ')COMPS";\n');
console.log(`Extracted ${Object.keys(classes).length} classes, ${Object.values(classes).reduce((n,c) => n+c.fields.length,0)} fields, ` +
  `${Object.values(classes).reduce((n,c) => n+c.fields.filter(f => f.tooltip).length,0)} field tooltips, ${components.length} addable components`);
if (missingTips.size) console.warn('Unresolved Chinese tooltip keys (omitted): ' + [...missingTips].sort().join(', '));
