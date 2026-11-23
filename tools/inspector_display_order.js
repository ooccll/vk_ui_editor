// Display order is deliberately separate from serialization/default metadata.
const fs = require('fs');
const baseline = require('./inspector_order_baseline.json');

function build(units, classes, components, helpers) {
  const {name, props, value, walk, resolveType} = helpers;
  const records = {};
  function inspectorUri(node, unit, seen = new Set()) {
    if (!node) return '';
    const known = value(node, unit.vars);
    if (typeof known === 'string') return known;
    if (node.type === 'LogicalExpression') return inspectorUri(node.right, unit, seen);
    if (node.type === 'Identifier' && !seen.has(node.name)) {
      seen.add(node.name);
      let init;
      walk(unit.ast, n => { if (n.type === 'VariableDeclarator' && n.id.name === node.name) init = n.init; });
      return inspectorUri(init, unit, seen);
    }
    if (node.type === 'CallExpression' && name(node.callee).endsWith('.join')) {
      const parts = node.arguments.map(n => value(n, unit.vars)).filter(v => typeof v === 'string');
      if (parts[0]?.startsWith('packages/')) return 'project://' + parts.join('/');
    }
    return '';
  }
  for (const unit of units) walk(unit.ast, node => {
    if (node.type !== 'CallExpression' || name(node.callee) !== 'cc.Class') return;
    const c = props(node.arguments[0]), type = resolveType.className(node, unit);
    if (!type) return;
    const editor = props(c.editor);
    const raw = Object.entries(props(c.properties, unit)).map(([key, decl]) => {
      const attrs = props(decl), visible = value(attrs.visible, unit.vars);
      return {name: key, visible: visible !== false && (!key.startsWith('_') || !!attrs.visible)};
    });
    records[type] = {unit, inspector: editor.inspector, raw,
      mixins: (c.mixins?.elements || []).map(n => resolveType(n, unit))};
  });
  function inheritedFields(type, seen = new Set()) {
    if (!classes[type] || seen.has(type)) return [];
    seen.add(type);
    const fields = inheritedFields(classes[type].parent, seen);
    for (const f of classes[type].fields) {
      const i = fields.findIndex(p => p.name === f.name);
      if (i < 0) fields.push(f); else fields[i] = f;
    }
    return fields;
  }
  function declarations(type, seen = new Set()) {
    if (!records[type] || seen.has(type)) return [];
    seen.add(type);
    const out = declarations(classes[type]?.parent, new Set(seen));
    for (const r of [...records[type].mixins.flatMap(t => declarations(t, new Set(seen))), ...records[type].raw]) {
      const i = out.findIndex(p => p.name === r.name);
      if (i < 0) out.push(r); else out[i] = r;
    }
    return out;
  }
  function inspector(type, requireTemplate) {
    const seen = new Set();
    while (type && !seen.has(type)) {
      seen.add(type);
      const record = records[type];
      if (record?.inspector) {
        const uri = inspectorUri(record.inspector, record.unit);
        if (!uri && requireTemplate) throw new Error('Unresolved Inspector path in ' + record.unit.file);
        return {owner: type, uri};
      }
      type = classes[type]?.parent;
    }
    return null;
  }
  function isComponent(type, seen = new Set()) {
    if (type === 'cc.Component') return true;
    if (!classes[type] || seen.has(type)) return false;
    seen.add(type);
    return isComponent(classes[type].parent, seen);
  }
  function templateFields(uri, type) {
    const source = baseline.inspectors[uri];
    if (!source) throw new Error('Inspector order baseline is missing: ' + type + ' / ' + uri);
    const views = Object.values(source.views);
    const preferred = type.replace(/([a-z0-9])([A-Z])/g, '$1-$2').replace('.', '-').toLowerCase();
    const view = source.views[preferred] || views[0];
    if (!view || (!source.views[preferred] && views.some(v => JSON.stringify(v.fields) !== JSON.stringify(view.fields))))
      throw new Error('Ambiguous Inspector views: ' + type + ' / ' + uri);
    return view.fields;
  }
  const orders = {}, audit = {};
  const addable = new Set(components.map(({type}) => type));
  for (const type of new Set([...addable, ...Object.keys(records)])) {
    if (!addable.has(type) && !isComponent(type)) continue;
    const custom = inspector(type, addable.has(type));
    // Creator also inspects components that it can only generate or load from
    // existing data. Keep fallback editing when their template is unavailable.
    if (!addable.has(type) && !Object.hasOwn(baseline.inspectors, custom?.uri)) continue;
    const available = inheritedFields(type);
    // A private backing key must map to its existing public property, never
    // create another row. Underscored fallback fields keep their actual names.
    const canonical = key => available.find(f => f.name === key)?.name ||
      available.find(f => f.key === key || f.key === '_' + key || f.key === '_N$' + key || f.aliases?.includes(key))?.name || key;
    const generic = declarations(type).filter(p => p.visible).map(p => canonical(p.name));
    const order = custom ? templateFields(custom.uri, type).flatMap(p => p === '$properties' ? generic : [canonical(p)]) : generic;
    orders[type] = [...new Set(order)];
    audit[type] = {mode: custom ? 'inspector' : 'declaration',
      ...(custom ? {inspector: custom.uri, owner: custom.owner} : {}), order: orders[type]};
  }
  // Creator packs 2D/3D rotation and skew into one row; our existing virtual
  // properties use different names and must move together.
  const nodeNames = {angle: ['rotation'], eulerAngles: ['rotation'], anchor: ['anchorPoint'],
    size: ['contentSize'], skew: ['skewX', 'skewY'], group: ['groupIndex']};
  const uri = 'packages://inspector/share/node-section.js';
  orders['cc.Node'] = [...new Set(templateFields(uri, 'cc.Node').flatMap(p => nodeNames[p] || [p]))];
  audit['cc.Node'] = {mode: 'inspector', inspector: uri, owner: 'cc.Node', order: orders['cc.Node']};
  return {orders, audit};
}

function write(output, result) {
  fs.writeFileSync(output, '// Generated from local Creator Inspector templates and engine declarations.\n' +
    '// Regenerate with tools/generate_inspector_schema.js --order-output <header>.\n#pragma once\n' +
    'inline constexpr const char* kInspectorDisplayOrderJson = R"ORDER(' + JSON.stringify(result.orders) + ')ORDER";\n');
  console.log(`Generated display order for ${Object.keys(result.orders).length} node/component types`);
}
module.exports = {build, write};
