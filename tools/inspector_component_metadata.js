// Static component registration/default extraction. Never loads or executes engine code.
const fs = require('fs');
const path = require('path');
const supplements = require('./inspector_component_supplements.json');
const literal = value => ({type: 'Literal', value});
const object = entries => ({type: 'ObjectExpression', properties: Object.entries(entries).map(([key, value]) =>
  ({type: 'Property', key: literal(key), value, kind: 'init', computed: false}))});
const normalize = t => !t || t.includes('.') || ['Number', 'String', 'Boolean', 'Object', 'Array'].includes(t) ? t : 'cc.' + t;

function readUnit(file, acorn, env) {
  const bytes = fs.readFileSync(file);
  let source = bytes.toString('utf8');
  if (source.includes('\ufffd')) source = new TextDecoder('gb18030').decode(bytes);
  // This local engine declares TypeScript-style `this` parameters in JS callbacks.
  // Removing that annotation changes no declarative property or default.
  source = source.replace(/function\s*\(\s*this\s*\)/g, 'function ()');
  const decorators = [];
  source = source.replace(/^[ \t]*@(\w+)(?:\(([^]*?)\))?(?=\s*(?:@|export|class|(?:get |set )?\w))/gm,
    (whole, key, args, offset) => {
      decorators.push({key, args, offset});
      return whole.replace(/[^\r\n]/g, ' ');
    });
  let ast;
  try { ast = acorn.parse(source, {ecmaVersion: 'latest', sourceType: 'module'}); }
  catch (e) { throw new Error(file + ': ' + e.message); }
  for (const statement of [...ast.body]) {
    const cls = statement.type === 'ExportDefaultDeclaration' ? statement.declaration : statement;
    if (cls.type !== 'ClassDeclaration') continue;
    const classDecorators = decorators.filter(d => d.offset < cls.start && d.offset >
      (ast.body[ast.body.indexOf(statement) - 1]?.end || 0));
    const className = classDecorators.find(d => d.key === 'ccclass');
    if (!className) continue;
    const fields = {};
    for (const member of cls.body.body) {
      const key = member.key?.name || member.key?.value;
      if (!key || member.static) continue;
      const nearest = decorators.filter(d => d.offset < member.start && d.offset >
        (cls.body.body[cls.body.body.indexOf(member) - 1]?.end || cls.body.start));
      const attr = nearest.find(d => d.key === 'property');
      const argument = attr?.args ? acorn.parseExpressionAt('(' + attr.args + ')', 0, {ecmaVersion: 'latest'}) : object({});
      const options = argument.type === 'ObjectExpression' ? argument : object({type: argument});
      if (member.type === 'PropertyDefinition' && attr)
        fields[key] = member.value ? {...options, properties: [...options.properties,
          {type: 'Property', key: literal('default'), value: member.value, kind: 'init'}]} : options;
      if (member.kind === 'get' || member.kind === 'set') {
        if (!attr && !fields[key]) continue;
        const old = fields[key]?.properties || [];
        fields[key] = {...options, properties: [...old, ...options.properties,
          {type: 'Property', key: literal(member.kind), value: member.value, kind: 'init'}]};
      }
    }
    const menu = classDecorators.find(d => d.key === 'menu');
    const required = classDecorators.find(d => d.key === 'requireComponent');
    const disallow = classDecorators.find(d => d.key === 'disallowMultiple');
    const editor = {};
    if (menu) editor.menu = acorn.parseExpressionAt(menu.args, 0, {ecmaVersion: 'latest'});
    if (required) editor.requireComponent = acorn.parseExpressionAt(required.args, 0, {ecmaVersion: 'latest'});
    if (disallow) editor.disallowMultiple = disallow.args ? acorn.parseExpressionAt(disallow.args, 0, {ecmaVersion: 'latest'}) : literal(true);
    ast.body.push({type: 'ExpressionStatement', expression: {type: 'CallExpression',
      callee: {type: 'MemberExpression', object: {type: 'Identifier', name: 'cc'}, property: {type: 'Identifier', name: 'Class'}},
      arguments: [object({name: acorn.parseExpressionAt(className.args, 0, {ecmaVersion: 'latest'}),
        extends: cls.superClass, properties: object(fields),
        editor: object(editor)})]}});
  }
  return {ast, file, vars: {...env, $file: file}};
}

function typeResolver(units, name, value) {
  const declarations = new Map(), exported = new Map(), assigned = new Map();
  function visit(n, fn) {
    if (!n || typeof n !== 'object') return;
    if (n.type) fn(n);
    for (const v of Object.values(n)) {
      if (Array.isArray(v)) v.forEach(x => visit(x, fn)); else if (v && typeof v === 'object') visit(v, fn);
    }
  }
  function className(n, u) {
    const entry = n.arguments[0]?.properties?.find(p => name(p.key) === 'name');
    return normalize(value(entry?.value, u.vars) || assigned.get(n));
  }
  for (const u of units) {
    const vars = new Map(); declarations.set(u, vars);
    visit(u.ast, n => {
      if (n.type === 'VariableDeclarator' && n.init?.type === 'CallExpression' && name(n.init.callee) === 'cc.Class')
        assigned.set(n.init, name(n.id));
      if (n.type === 'AssignmentExpression' && n.right?.type === 'CallExpression' && name(n.right.callee) === 'cc.Class')
        assigned.set(n.right, name(n.left));
      if (n.type === 'VariableDeclarator') vars.set(name(n.id), n.init);
      if (n.type === 'ImportDeclaration') for (const spec of n.specifiers)
        vars.set(spec.local.name, {$import: n.source.value, member: spec.imported?.name});
      if (n.type === 'CallExpression' && name(n.callee) === 'cc.Class') {
        const t = className(n, u); if (t) exported.set(path.resolve(u.file), t);
      }
    });
  }
  const resolve = (n, u, seen = new Set()) => {
    if (!n) return '';
    const key = name(n);
    if (key.startsWith('.')) return normalize(key.slice(1));
    if (/^(cc\.|sp\.|dragonBones\.)/.test(key)) return key;
    if (seen.has(key)) return '';
    seen.add(key);
    const decl = declarations.get(u).get(key);
    const ref = value(n, u.vars);
    const module = decl?.$import || ref?.$require;
    if (module) {
      if (decl?.member) return normalize(decl.member);
      const target = path.resolve(path.dirname(u.file), module);
      return exported.get(target) || exported.get(target + '.js') ||
        normalize(path.basename(module).replace(/^CC/, ''));
    }
    if (decl?.type === 'CallExpression' && name(decl.callee) === 'cc.Class') return className(decl, u);
    if (decl) return resolve(decl, u, seen);
    return normalize(key);
  };
  resolve.className = className;
  return resolve;
}

function build(units, classes, helpers) {
  const {name, props, value, walk, resolveType, tooltip} = helpers;
  const records = {}, unresolved = [];
  for (const u of units) walk(u.ast, n => {
    if (n.type !== 'CallExpression' || name(n.callee) !== 'cc.Class') return;
    const c = props(n.arguments[0]), type = resolveType.className(n, u);
    if (!type) return;
    const record = {parent: resolveType(c.extends, u), defaults: {}, fields: [], unresolved: [],
      mixins: (c.mixins?.elements || []).map(x => resolveType(x, u))};
    const editor = value(c.editor, u.vars) || {};
    const editorNodes = props(c.editor?.right || c.editor);
    if (editor.menu) record.menu = editor.menu.split('/').map(p => {
      const localized = p.startsWith('i18n:') ? tooltip(p) : p;
      if (!localized) throw new Error('Unresolved component menu localization: ' + editor.menu);
      return localized;
    }).join('/');
    if (editor.disallowMultiple) record.disallowMultiple = true;
    const dependency = editorNodes.requireComponent;
    // Creator evaluates global references when registering each cc.Class.
    if (dependency && name(dependency) !== supplements.unregisteredDependencyGlobals?.[type])
      record.requireComponent = resolveType(dependency, u);
    for (const [key, decl] of Object.entries(props(c.properties, u))) {
      const a = props(decl);
      if (a.get || a.set || value(a.serializable, u.vars) === false || decl?.type === 'FunctionExpression') continue;
      if (name(a.default || decl) === 'undefined' || supplements.omit?.[type]?.includes(key)) continue;
      const storage = a.notify ? '_N$' + key : key;
      let def = value(a.default || decl, u.vars);
      if (a.default?.type === 'FunctionExpression' || a.default?.type === 'ArrowFunctionExpression') {
        const returns = [];
        walk(a.default.body, x => { if (x.type === 'ReturnStatement') returns.push(x.argument); });
        def = value(a.default.body.type === 'BlockStatement' ? returns[0] : a.default.body, u.vars);
      }
      if (def === undefined || def?.$require || (decl.type === 'ObjectExpression' && !a.default)) {
        if (Object.hasOwn(supplements.defaults?.[type] || {}, storage)) def = supplements.defaults[type][storage];
        else if (!a.default && (classes[resolveType(decl, u)] || name(decl) === 'cc.Node') && name(decl).split('.').length <= 2) def = null;
        else { record.unresolved.push(storage); continue; }
      }
      if (typeof def === 'object' && def !== null && !Array.isArray(def) && Object.keys(def).some(k => k.startsWith('$'))) {
        record.unresolved.push(storage); continue;
      }
      record.defaults[storage] = def;
      // Creator's deserializer reads the historical key when one is declared.
      // Keep both spellings in newly added components without adding an extra
      // inspector row for the same property.
      const historical = value(a.formerlySerializedAs, u.vars);
      if (typeof historical === 'string' && historical) record.defaults[historical] = def;
      const attrType = a.type?.type === 'ArrayExpression' ? a.type.elements[0] : a.type;
      const field = {name: key, key: storage, label: key.replace(/^_N\$|^_/, ''), default: def};
      if (attrType) field.type = resolveType(attrType, u);
      if (Array.isArray(def)) field.array = true;
      if (value(a.visible, u.vars) === false) field.hidden = true;
      const tip = tooltip(value(a.tooltip, u.vars)); if (tip) field.tooltip = tip;
      record.fields.push(field);
    }
    records[type] = record;
  });
  for (const [type, patch] of Object.entries(supplements.classes || {})) {
    records[type] = {...records[type], ...patch};
    classes[type] ||= {parent: patch.parent || '', fields: patch.fields || []};
  }
  // Add serialized private fields absent from the public-property editor. Keep custom
  // inspector virtual fields/aliases and avoid duplicate storage rows.
  for (const [type, record] of Object.entries(records)) {
    classes[type] ||= {parent: record.parent, fields: []};
    classes[type].fields = classes[type].fields.filter(f => !supplements.omit?.[type]?.includes(f.name));
    for (const mixin of record.mixins || []) {
      if (!records[mixin]) continue; // Plain JS method mixins have no cc.Class properties.
      for (const field of classes[mixin]?.fields || []) if (!classes[type].fields.some(p => p.name === field.name))
        classes[type].fields.push(field);
    }
    for (const field of record.fields) if (!['_styleFlags', '_alignFlags'].includes(field.key) &&
      !classes[type].fields.some(p => p.key === field.key || p.aliases?.includes(field.key)))
      classes[type].fields.push({...field, storedOnly: true});
    // Some cc.Class fields are declared null and initialized by the engine constructor.
    const initialized = supplements.constructorDefaults?.[type];
    if (initialized) {
      Object.assign(record.defaults, initialized);
      for (const field of classes[type].fields)
        if (Object.hasOwn(initialized, field.key)) field.default = initialized[field.key];
    }
    if (record.disallowMultiple) classes[type].disallowMultiple = true;
    if (record.requireComponent) classes[type].requireComponent = record.requireComponent;
  }
  function component(type, seen = new Set()) {
    if (type === 'cc.Component') return true;
    if (!records[type] || seen.has(type)) return false;
    seen.add(type); return component(records[type].parent, seen);
  }
  for (const [type, record] of Object.entries(records))
    if (record.menu && !component(type)) throw new Error('Unresolved component inheritance for menu class: ' + type);
  const defaults = (type, seen = new Set()) => {
    if (!records[type] || seen.has(type)) return {};
    seen.add(type);
    if (records[type].unresolved?.length) unresolved.push(type + ': ' + records[type].unresolved.join(', '));
    return Object.assign({}, defaults(records[type].parent, seen),
      ...(records[type].mixins || []).map(t => defaults(t, new Set(seen))), records[type].defaults);
  };
  const catalog = Object.entries(records).filter(([t, r]) => r.menu && component(t) && t !== 'cc.Component').map(([type, r]) => {
    const parts = r.menu.split('/');
    return {type, name: parts.pop(), category: parts.join('/'), defaults: defaults(type)};
  });
  for (const entry of catalog) {
    let t = entry.type; const seen = new Set();
    while (records[t] && !seen.has(t)) {
      seen.add(t);
      const dependency = records[t].requireComponent;
      if (dependency && !catalog.some(c => c.type === dependency)) throw new Error('Missing dependency template: ' + dependency);
      t = records[t].parent;
    }
  }
  if (unresolved.length) throw new Error('Unresolved serialized component defaults:\n' + [...new Set(unresolved)].join('\n'));
  return catalog.sort((a, b) => a.category.localeCompare(b.category, 'zh') || a.name.localeCompare(b.name));
}
module.exports = {readUnit, typeResolver, build};
