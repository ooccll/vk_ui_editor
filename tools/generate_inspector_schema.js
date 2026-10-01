// Development-only: extract declarative property metadata from the project's Creator engine.
const fs = require('fs');
const path = require('path');
const acorn = require('../gui_imgui/build/inspector_tools/node_modules/acorn');
const engine = process.argv[2];
if (!engine) throw new Error('Usage: node tools/generate_inspector_schema.js <engine> [project]');
const env = {
  'cc.TextAlignment': {LEFT: 0, CENTER: 1, RIGHT: 2},
  'cc.VerticalTextAlignment': {TOP: 0, CENTER: 1, BOTTOM: 2},
  'WidgetManager.AlignMode': {ONCE: 0, ON_WINDOW_RESIZE: 1, ALWAYS: 2},
  'WidgetManager._AlignFlags': {TOP: 1, MID: 2, BOT: 4, LEFT: 8, CENTER: 16, RIGHT: 32},
  'cc.macro.BlendFactor': {ZERO: 0, ONE: 1, SRC_COLOR: 768, ONE_MINUS_SRC_COLOR: 769,
    SRC_ALPHA: 770, ONE_MINUS_SRC_ALPHA: 771, DST_ALPHA: 772, ONE_MINUS_DST_ALPHA: 773,
    DST_COLOR: 774, ONE_MINUS_DST_COLOR: 775, SRC_ALPHA_SATURATE: 776},
};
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
function props(n) {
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
    if (typeof x !== 'number') return undefined;
    return n.operator === '-' ? -x : n.operator === '~' ? ~x : x;
  }
  if (n.type === 'BinaryExpression') {
    const a = value(n.left, vars), b = value(n.right, vars);
    if (typeof a !== 'number' || typeof b !== 'number') return undefined;
    return ({'|': () => a | b, '&': () => a & b, '<<': () => a << b,
      '+': () => a + b, '-': () => a - b, '*': () => a * b, '/': () => a / b})[n.operator]?.();
  }
  if (n.type === 'CallExpression' && name(n.callee) === 'cc.Enum') {
    const out = value(n.arguments[0], vars) || {}; let prev = -1;
    for (const k of Object.keys(out)) { if (out[k] === -1) out[k] = prev + 1; prev = out[k]; }
    return out;
  }
  if (n.type === 'CallExpression' && name(n.callee) === 'require') return {$require: value(n.arguments[0], vars)};
  if (n.type === 'NewExpression' || (n.type === 'CallExpression' && ['cc.v2', 'cc.v3', 'cc.size', 'cc.color'].includes(name(n.callee)))) {
    const t = ({'cc.v2': 'cc.Vec2', 'cc.v3': 'cc.Vec3', 'cc.size': 'cc.Size', 'cc.color': 'cc.Color'})[name(n.callee)] || name(n.callee);
    const a = n.arguments.map(x => value(x, vars));
    const keys = {'cc.Vec2': ['x', 'y'], 'cc.Vec3': ['x', 'y', 'z'], 'cc.Size': ['width', 'height'],
      'cc.Color': ['r', 'g', 'b', 'a']}[t];
    if (!Array.isArray(keys)) return undefined;
    const o = {__type__: t}; keys.forEach((k, i) => o[k] = a[i] ?? (t === 'cc.Color' ? 255 : 0));
    return o;
  }
}
function files(root) {
  if (!fs.existsSync(root)) return [];
  return fs.readdirSync(root, {withFileTypes: true}).flatMap(e =>
    e.isDirectory() ? (['node_modules', '.git', 'external', 'test'].includes(e.name) ? [] : files(path.join(root, e.name))) :
      e.name.endsWith('.js') ? [path.join(root, e.name)] : []);
}
const units = [];
for (const f of [...files(path.join(engine, 'cocos2d')), ...files(path.join(engine, 'extensions')),
  ...(process.argv[3] ? files(path.join(process.argv[3], 'assets', 'Script')) : [])]) {
  try { units.push({ast: acorn.parse(fs.readFileSync(f, 'utf8'), {ecmaVersion: 'latest', sourceType: 'script'}), vars: {...env}}); }
  catch (e) { if (!String(e).includes('sourceType')) console.error(path.basename(f), e.message); }
}
for (let pass = 0; pass < 4; pass++) {
  for (const u of units) walk(u.ast, n => {
    if (n.type === 'VariableDeclarator' && n.id.type === 'Identifier') {
      const v = value(n.init, u.vars); if (v !== undefined) u.vars[n.id.name] = v;
    }
    if (n.type === 'AssignmentExpression') {
      const k = name(n.left), v = value(n.right, u.vars);
      if (k && v !== undefined) { u.vars[k] = v; if (k.startsWith('cc.')) env[k] = v; }
    }
  });
}
const classes = {};
for (const u of units) walk(u.ast, n => {
  if (n.type !== 'CallExpression' || name(n.callee) !== 'cc.Class') return;
  const c = props(n.arguments[0]), t = value(c.name, u.vars);
  if (!t || typeof t !== 'string') return;
  const raw = props(c.properties), fields = [], used = new Set();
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
      key = found[0] || key;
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
    if (type && !type.startsWith('cc.') && !enums) type = type.replace(/^\[|\]$/g, '');
    if (enums?.$require) enums = undefined;
    if (type && !type.includes('.') && !['String', 'Number', 'Boolean', 'Object'].includes(type) && !enums) type = 'cc.' + type;
    if (a.type?.type === 'ArrayExpression') type = name(a.type.elements[0]);
    const item = {name: publicName, key, label: value(a.displayName, u.vars) || publicName.replace(/([a-z0-9])([A-Z])/g, '$1 $2').replace(/^./, s => s.toUpperCase())};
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
  const ext = value(c.extends, u.vars);
  let parent = name(c.extends);
  if (ext?.$require) parent = path.basename(ext.$require).replace(/^CC/, 'cc.');
  if (parent && !parent.startsWith('cc.')) parent = 'cc.' + parent;
  classes[t] = {parent, fields};
});
const output = JSON.stringify(classes);
fs.writeFileSync(path.join(__dirname, '../gui_imgui/inspector_schema_data.h'),
  '// Generated by tools/generate_inspector_schema.js; property metadata only.\n#pragma once\n' +
  'inline constexpr const char* kInspectorSchemaJson = R"SCHEMA(' + output + ')SCHEMA";\n');
console.log(`Extracted ${Object.keys(classes).length} classes, ${Object.values(classes).reduce((n,c) => n+c.fields.length,0)} fields`);
