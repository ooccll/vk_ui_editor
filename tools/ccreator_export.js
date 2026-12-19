'use strict';
// Runs the project's original exporter with an offline AssetDB. Embedded in the GUI at build time.
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const crypto = require('crypto');
const cp = require('child_process');

const hash = bytes => crypto.createHash('sha256').update(bytes).digest('hex');
const parseJson = bytes => JSON.parse(bytes.toString('utf8').replace(/^\uFEFF/, ''));
const readJson = filename => parseJson(fs.readFileSync(filename, 'utf8'));
const copy = value => JSON.parse(JSON.stringify(value));
function xmlElements(filename, xpath, attribute) {
  // Use Windows' XML parser for XML resources, including quoted attributes, entities and external TSX files.
  const script = '[Console]::InputEncoding=[System.Text.Encoding]::UTF8;[Console]::OutputEncoding=[System.Text.Encoding]::UTF8;' +
    '$xmlRequest=[Console]::ReadLine()|ConvertFrom-Json;$xmlDocument=New-Object System.Xml.XmlDocument;' +
    '$xmlDocument.XmlResolver=$null;$xmlDocument.Load($xmlRequest.filename);' +
    '$xmlItems=@($xmlDocument.SelectNodes($xmlRequest.xpath)|ForEach-Object{[PSCustomObject]@{type=$_.LocalName;value=$_.GetAttribute($xmlRequest.attribute)}});' +
    '[Console]::Write((ConvertTo-Json -InputObject $xmlItems -Compress))';
  const result = cp.spawnSync('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command', script], {
    input: JSON.stringify({filename, xpath, attribute}) + '\n', encoding: 'utf8', windowsHide: true, timeout: 10000});
  if (result.status !== 0) throw Error('XML 资源解析失败：' + filename + '，' + (result.stderr || String(result.error)));
  return JSON.parse(result.stdout.replace(/^\uFEFF/, ''));
}
function within(filename, root) {
  const rel = path.relative(root, filename);
  return rel && !rel.startsWith('..' + path.sep) && rel !== '..' && !path.isAbsolute(rel);
}
function projectFor(prefab) {
  for (let dir = path.dirname(prefab); ; dir = path.dirname(dir)) {
    if (fs.existsSync(path.join(dir, 'assets')) && fs.existsSync(path.join(dir, 'packages', 'creator-luacpp-support'))) {
      if (!within(prefab, path.join(dir, 'assets'))) throw Error('预制必须保存在工程 assets 目录内');
      return dir;
    }
    if (path.dirname(dir) === dir) break;
  }
  throw Error('未找到预制所属的 Creator 工程或 creator-luacpp-support 扩展');
}

function metadataStamp(filename) {
  const {dev, ino, size, mtimeNs, ctimeNs} = fs.statSync(filename, {bigint: true});
  return `${dev}:${ino}:${size}:${mtimeNs}:${ctimeNs}`;
}
function metadataIdentity(meta) {
  const uuid = meta.uuid || null;
  const children = uuid ? Object.entries(meta.subMetas || {}).filter(([, sub]) => sub.uuid)
    .map(([name, sub]) => [name, sub.uuid]) : [];
  return [uuid, children];
}
function metadataChanged(filename) {
  return Error('资源元数据在导出期间已改变，请重新生成：' + filename);
}
function stableMetadata(filename, stamp, bytes = fs.readFileSync(filename)) {
  if (metadataStamp(filename) !== stamp) throw metadataChanged(filename);
  return {meta: parseJson(bytes), digest: hash(bytes)};
}
function readMetadataIndex(filename) {
  try {
    const cache = readJson(filename);
    if (cache.version !== 1 || !Array.isArray(cache.files) || cache.hash !== hash(JSON.stringify(cache.files)))
      return new Map();
    const validUuid = value => typeof value === 'string' && value.length > 0;
    for (const [file, [stamp, [uuid, children]]] of cache.files) {
      if (typeof file !== 'string' || typeof stamp !== 'string' || (uuid !== null && !validUuid(uuid)) ||
          !Array.isArray(children) || !children.every(child => Array.isArray(child) &&
            child.length === 2 && typeof child[0] === 'string' && validUuid(child[1]))) return new Map();
    }
    return new Map(cache.files);
  } catch (_) { return new Map(); }
}
function metadataIndexPath(cache, project, resources) {
  const root = resources && fs.existsSync(resources) ? fs.realpathSync(resources) : resources ? path.resolve(resources) : '';
  const key = hash(JSON.stringify([fs.realpathSync(project).toLowerCase(), root.toLowerCase()])).slice(0, 24);
  return path.join(cache, 'dx-meta-' + key + '.json');
}

function createOfflineDb(project, resources, defaults, cache = '') {
  const assets = path.join(project, 'assets'), records = new Map(), byPath = new Map(), locations = new Map();
  const isDx = path.basename(fs.realpathSync(project)) === 'project_hd';
  const schema = path.join(project, 'packages', 'creator-luacpp-support', 'CreatorReader.fbs');
  const schemaText = isDx && fs.existsSync(schema) ? fs.readFileSync(schema, 'utf8') : '';
  const fullscreenWidgets = /targetType\s*:\s*WidgetTargetType/.test(schemaText);
  const wrapLayout = /enum\s+LayoutType\s*:[^{]+\{[^}]*\bWrap\s*=\s*4\b/.test(schemaText) &&
    /\bwrapRowReverse\s*:/.test(schemaText) && /\bwrapItemVerticalAlign\s*:/.test(schemaText);
  const modernTipDirections =
    /enum\s+ButtonTipsAlignment\s*:\s*\w+\s*\{\s*AUTO\s*=\s*1\b/.test(schemaText);
  const virtualFiles = new Map(), normalized = new Map(), loadedSources = new Map();
  const conflicts = new Map(), usedConflicts = new Map();
  const loadedMetadata = new Map(), metadataFailures = new Map();
  const indexPath = isDx && cache ? metadataIndexPath(cache, project, resources) : '';
  const previousIndex = indexPath ? readMetadataIndex(indexPath) : null;
  const nextIndex = new Map();
  let indexChanged = false;
  const defaultMap = new Map(defaults.map(c => [c.type, c.defaults]));
  function register(record) {
    const previous = records.get(record.uuid);
    if (previous && previous.source !== record.source) {
      if (!conflicts.has(record.uuid)) conflicts.set(record.uuid, new Set([previous.source]));
      conflicts.get(record.uuid).add(record.source);
    } else records.set(record.uuid, record);
  }
  function conflictMessage(uuid) {
    return '资源 UUID 重复：' + uuid + '，' + [...conflicts.get(uuid)].sort().join('，');
  }
  function checkConflict(uuid, locationUuid = uuid) {
    if (!conflicts.has(uuid)) return;
    const message = conflictMessage(uuid) + (locations.has(locationUuid) ? '；' + locations.get(locationUuid) : '');
    usedConflicts.set(uuid, message);
    throw Error(message);
  }
  function assertNoResourceFailures() {
    const failures = [...usedConflicts.values(), ...metadataFailures.values()];
    if (failures.length) throw Error(failures.join('\n'));
  }
  function conflictWarnings() {
    return [...conflicts.keys()].sort().map(uuid => '已跳过与本次导出无关的冲突；' + conflictMessage(uuid));
  }
  function indexMetadata(filename, mount) {
    const source = filename.slice(0, -5);
    let metadata, identity, file;
    if (previousIndex) {
      const stamp = metadataStamp(filename);
      const previous = previousIndex.get(filename);
      if (previous && previous[0] === stamp) {
        identity = previous[1];
      } else {
        metadata = stableMetadata(filename, stamp);
        identity = metadataIdentity(metadata.meta);
        indexChanged = true;
      }
      nextIndex.set(filename, [stamp, identity]);
      file = {filename, stamp, metadata, identity};
    } else {
      metadata = {meta: readJson(filename)};
      identity = metadataIdentity(metadata.meta);
    }
    const [uuid, children] = identity;
    if (!uuid) return;
    const record = {uuid, source, mount, meta: metadata?.meta, imported: source, file};
    register(record); byPath.set(path.resolve(source).toLowerCase(), record);
    for (const [name, uuid] of children) {
      register({uuid, source, mount, meta: metadata?.meta.subMetas[name], parent: record, subName: name, file});
    }
  }
  function index(dir, mount, visited = new Set()) {
    if (!fs.existsSync(dir)) return;
    const real = fs.realpathSync(dir).toLowerCase();
    if (visited.has(real)) return;
    visited.add(real);
    for (const entry of fs.readdirSync(dir, {withFileTypes: true})) {
      const filename = path.join(dir, entry.name);
      if (entry.isDirectory() || (entry.isSymbolicLink() && fs.statSync(filename).isDirectory())) index(filename, mount, visited);
      else if (entry.name.endsWith('.meta')) indexMetadata(filename, mount);
    }
  }
  if (resources) index(path.join(resources, 'static', 'default-assets'), path.join(resources, 'static', 'default-assets'));
  index(path.join(project, 'temp', 'internal'), path.join(project, 'temp', 'internal'));
  index(assets, assets);
  if (previousIndex && (indexChanged || previousIndex.size !== nextIndex.size)) {
    try {
      const files = [...nextIndex];
      atomicWrite(indexPath, JSON.stringify({version: 1, files, hash: hash(JSON.stringify(files))}));
    } catch (_) { /* The index is disposable. The current export uses the actual inventory. */ }
  }
  function useMetadata(file, bytes) {
    try {
      if (!file.metadata) {
        const metadata = stableMetadata(file.filename, file.stamp, bytes);
        if (JSON.stringify(metadataIdentity(metadata.meta)) !== JSON.stringify(file.identity))
          throw metadataChanged(file.filename);
        file.metadata = metadata;
      } else if (bytes && hash(bytes) !== file.metadata.digest) throw metadataChanged(file.filename);
      loadedMetadata.set(file.filename, file.metadata.digest);
      return file.metadata.meta;
    } catch (error) {
      metadataFailures.set(file.filename, error.message);
      throw error;
    }
  }
  function verifyMetadataRead(filename, bytes) {
    if (!previousIndex || !filename.toLowerCase().endsWith('.meta')) return;
    const r = byPath.get(path.resolve(filename.slice(0, -5)).toLowerCase());
    if (r?.file) useMetadata(r.file, bytes);
  }
  function record(uuid) {
    checkConflict(uuid);
    const r = records.get(uuid);
    if (!r || !fs.existsSync(r.source)) throw Error('无法解析资源 UUID：' + uuid + (locations.has(uuid) ? '；' + locations.get(uuid) : ''));
    if (r.parent) checkConflict(r.parent.uuid, uuid);
    if (r.file) {
      const meta = useMetadata(r.file);
      if (r.parent) {
        r.parent.meta = meta;
        r.meta = meta.subMetas[r.subName];
      } else r.meta = meta;
    }
    return r;
  }
  function sourceRecord(filename) {
    const r = byPath.get(path.resolve(filename).toLowerCase());
    if (!r) throw Error('资源缺少有效 .meta：' + filename);
    return record(r.uuid);
  }
  function spriteFor(texture) {
    const sub = Object.values(texture.meta.subMetas || {}).find(s => s.importer === 'sprite-frame');
    if (!sub) throw Error('贴图缺少 SpriteFrame 子资源：' + texture.source);
    return sub.uuid;
  }
  function importedFile(uuid) {
    const r = record(uuid);
    if (r.prepared) return r.imported;
    let data;
    switch (r.meta.importer) {
      case 'sprite-frame':
        data = {__type__: 'cc.SpriteFrame', content: {name: r.subName,
          texture: r.meta.rawTextureUuid, atlas: r.parent && r.parent.meta.type === 'Texture Packer' ? r.parent.uuid : ''}};
        break;
      case 'ttf-font': data = {__type__: 'cc.TTFFont'}; break;
      case 'bitmap-font': {
        const content = fs.readFileSync(r.source, 'utf8');
        const textPage = /\bpage\s+[^\r\n]*\bfile="([^"]+)"/.exec(content);
        const page = content.trimStart().startsWith('<') ? xmlElements(r.source, '//page[@file]', 'file')[0]?.value : textPage && textPage[1];
        const texture = r.meta.textureUuid ? record(r.meta.textureUuid) : page && sourceRecord(path.resolve(path.dirname(r.source), page));
        if (!texture) throw Error('位图字体缺少贴图：' + r.source);
        data = {__type__: 'cc.BitmapFont', _name: path.basename(r.source, path.extname(r.source)), spriteFrame: {__uuid__: spriteFor(texture)}};
        break;
      }
      case 'animation-clip':
        data = readJson(r.source); data._name = path.basename(r.source, path.extname(r.source)); break;
      case 'tiled-map': {
        const textures = [];
        function images(filename, seen = new Set()) {
          if (seen.has(filename)) return; seen.add(filename);
          for (const element of xmlElements(filename, '//image[@source] | //tileset[@source]', 'source')) {
            const dependency = path.resolve(path.dirname(filename), element.value);
            if (element.type === 'tileset') images(dependency, seen);
            else textures.push({__uuid__: sourceRecord(dependency).uuid});
          }
        }
        images(r.source); data = {textures}; break;
      }
    }
    if (data) {
      r.imported = path.join(project, '__prefab_preview_offline__', uuid + '.json');
      virtualFiles.set(r.imported, Buffer.from(JSON.stringify(data)));
    } else r.imported = r.source;
    r.prepared = true;
    return r.imported;
  }
  const dxScrollbarKeys = {
    'cc.ScrollView': ['_N$content', '_N$horizontalScrollBar', '_N$verticalScrollBar'],
    'cc.Scrollbar': ['_N$handle', 'handleButton', 'fixedHandleLength', 'wheelScrollStep',
      'decrementButton', 'incrementButton', 'scrollStep']
  };
  function normalize(filename) {
    // The root prefab is opened by path, so it may never pass through uuidToFspath.
    if (byPath.has(path.resolve(filename).toLowerCase())) sourceRecord(filename);
    if (normalized.has(filename)) return normalized.get(filename);
    const raw = fs.readFileSync(filename), parsed = JSON.parse(raw.toString('utf8').replace(/^\uFEFF/, ''));
    loadedSources.set(filename, hash(raw));
    if (!Array.isArray(parsed)) throw Error('预制对象列表无效：' + filename);
    // The editor keeps deleted objects as null tombstones so existing __id__ values
    // remain stable in the saved prefab.  The original converter iterates every
    // array slot and expects an object, so compact only this in-memory export copy.
    const remap = new Map(), objects = [];
    for (let i = 0; i < parsed.length; ++i) if (parsed[i] !== null) {
      remap.set(i, objects.length); objects.push(parsed[i]);
    }
    if (objects.length !== parsed.length) {
      const rewrite = value => {
        if (Array.isArray(value)) { for (const child of value) rewrite(child); return; }
        if (!value || typeof value !== 'object') return;
        if (Object.hasOwn(value, '__id__') && Number.isInteger(value.__id__)) {
          const next = remap.get(value.__id__);
          if (next === undefined) throw Error('预制包含指向已删除对象的引用：对象 ' + value.__id__);
          value.__id__ = next;
        }
        for (const child of Object.values(value)) rewrite(child);
      };
      for (const object of objects) rewrite(object);
    }
    for (let i = 0; i < objects.length; ++i) {
      const o = objects[i];
      if (isDx && !fullscreenWidgets && o.__type__ === 'cc.Widget' && (o['_N$targetType'] === 1 ||
          (o['_N$sizeAnchorTargetType'] === 1 && (o.sizeAnchorWidth || o.sizeAnchorHeight)))) {
        throw Error('全屏 Widget 需要 DX r7137 或更新的导出器，请更新当前工程的 creator-luacpp-support：' + filename);
      }
      if (isDx && o.__type__ === 'cc.Layout' && (o['_N$layoutType'] ?? o._layoutType) === 4) {
        if (!wrapLayout) {
          throw Error('自动换行 Layout 需要 DX r7794 或更新的导出器，请更新当前工程的 creator-luacpp-support：' + filename);
        }
        o['_N$layoutType'] = 4;
        o['_N$horizontalDirection'] ??= o._horizontalDirection ?? 0;
        o['_N$verticalDirection'] ??= o._verticalDirection ?? 1;
      }
      if (isDx && o.__type__ === 'cc.NodeLoadPrefab-EditorOnly') {
        // Creator filters these references on the entry prefab. Nested sources bypass
        // that filter and may use the first component of a render target directly.
        const owner = objects[o.node?.__id__];
        if (Array.isArray(owner?._components)) owner._components = owner._components.filter(ref => ref?.__id__ !== i);
        continue;
      }
      if (isDx && o.__type__ === 'cc.Toggle') {
        // The native parser prefers the serialized fields when both forms exist.
        // Apply aliases before the default table fills missing fields with null.
        for (const key of ['transition', 'target', 'interactable', 'isChecked', 'enableCheckedSprites',
          'normalSprite', 'hoverSprite', 'pressedSprite', 'disabledSprite',
          'checkedNormalSprite', 'checkedHoverSprite', 'checkedPressedSprite', 'checkedDisabledSprite']) {
          const stored = '_N$' + key;
          if (Object.hasOwn(o, stored)) o[key] = o[stored];
          else if (Object.hasOwn(o, key)) o[stored] = o[key];
        }
      }
      // Only zero is unambiguously from the old enum. Other old values overlap the current enum.
      if (modernTipDirections && o.buttonTipsAlignment === 0 &&
          (o.__type__ === 'cc.Button' || o.__type__ === 'cc.Toggle')) o.buttonTipsAlignment = 3;
      if (isDx && Object.hasOwn(dxScrollbarKeys, o.__type__)) {
        for (const stored of dxScrollbarKeys[o.__type__]) {
          if (Object.hasOwn(o, stored)) continue;
          const key = stored.startsWith('_N$') ? stored.slice(3) : stored;
          const alias = ['_' + key, '_N$' + key, key].find(name => Object.hasOwn(o, name));
          if (alias) o[stored] = o[alias];
        }
        if (o.__type__ === 'cc.ScrollView' && Object.hasOwn(o, '_N$content')) o.content = o._N$content;
      }
      const defs = defaultMap.get(o.__type__);
      if (defs) for (const [key, value] of Object.entries(defs)) if (!Object.hasOwn(o, key)) o[key] = copy(value);
      const owner = o.node && objects[o.node.__id__], node = owner ? owner._name : o._name;
      function refs(v, property) {
        if (!v || typeof v !== 'object') return;
        if (v.__uuid__) locations.set(v.__uuid__, '预制 ' + filename + '，节点 ' + (node || '') + '，组件 ' + o.__type__ + '，字段 ' + property + '，对象 ' + i);
        for (const [key, child] of Object.entries(v)) refs(child, property ? property + '/' + key : key);
      }
      refs(o, '');
      if (o.__type__ === 'cc.ScrollView' && (!o.content || !objects[o.content.__id__]))
        throw Error('ScrollView 的 Content 引用为空或无效：节点 ' + node + '，对象 ' + i);
    }
    const bytes = Buffer.from(JSON.stringify(objects)); normalized.set(filename, bytes); return bytes;
  }
  const assetdb = {uuidToFspath: uuid => record(uuid).source,
    mountInfoByUuid: uuid => ({path: record(uuid).mount}),
    _uuid2meta: new Proxy({}, {get: (_, uuid) => {const r = record(uuid); return {...r.meta, __subMetas__: r.meta.subMetas || {}};}})};
  function lookupExportAsset(uuid) {
    const asset = record(uuid);
    return [importedFile(uuid), asset.meta];
  }
  // DX calls get(uuid); VK and older exporters index by UUID.
  const uuidmap = new Proxy({}, {
    get: (_, key) => key === 'get' ? lookupExportAsset : lookupExportAsset(key)
  });
  return {assets, assetdb, record, importedFile, normalize, virtualFiles, loadedSources, loadedMetadata, verifyMetadataRead,
    beginConversion: () => {usedConflicts.clear(); metadataFailures.clear(); loadedMetadata.clear();},
    assertNoResourceFailures, conflictWarnings, uuidmap};
}

function convert(project, prefab, defaults, resources, database) {
  const packages = path.join(project, 'packages');
  const core = path.join(packages, 'creator-luacpp-support', 'core');
  // The DX parser uses these sibling packages for exported UI properties.
  const parserDependencies = new Set([
    '_common/lib/atlas-animation-groups.js',
    'button-hit-area/geometry.js',
    'font-scheme-editor/lib/catalog.js',
    'font-scheme-editor/lib/tables.js',
    'localization-editor/binding.js',
    'localization-editor/export.js',
    'localization-editor/rich-text.js',
    'localization-editor/tables.js'
  ].map(relative => path.resolve(packages, relative)));
  const db = database || createOfflineDb(project, resources, defaults), output = new Map(), handles = new Map();
  let serial = 100;
  db.beginConversion();
  // Normalize the root first so resource failures carry node/property locations.
  db.normalize(prefab);
  const safeFs = {
    readFileSync(filename, options) {
      const p = String(filename);
      if (within(p, path.join(project, 'library'))) throw Error('离线导出不得读取 Creator library：' + p);
      const bytes = db.virtualFiles.get(p) || (p.toLowerCase().endsWith('.prefab') ? db.normalize(p) : fs.readFileSync(p));
      db.verifyMetadataRead(p, bytes);
      return options ? bytes.toString(typeof options === 'string' ? options : options.encoding || 'utf8') : bytes;
    },
    existsSync: fs.existsSync.bind(fs), statSync: fs.statSync.bind(fs), readdirSync: fs.readdirSync.bind(fs),
    realpathSync: fs.realpathSync.bind(fs),
    openSync(filename, flags) {
      if (flags !== 'w') throw Error('转换器打开文件的方式不受支持：' + flags);
      const fd = serial++; handles.set(fd, filename); output.set(filename, ''); return fd;
    },
    writeSync(fd, bytes) {const p = handles.get(fd); if (!p) throw Error('无效输出句柄'); output.set(p, output.get(p) + String(bytes));},
    close: fd => handles.delete(fd), closeSync: fd => handles.delete(fd)
  };
  const errors = [], warnings = [];
  const profilePath = path.join(project, 'settings', 'project.json');
  const profile = fs.existsSync(profilePath) ? readJson(profilePath) : {'collision-matrix': [[true]]};
  const Editor = {Project: {path: project}, log() {}, warn: x => warnings.push(String(x)), error: (...args) => errors.push(args.map(String).join(' ')),
    remote: {assetdb: db.assetdb, Profile: {load: () => ({data: profile})}}};
  const context = vm.createContext({Buffer, Editor, console: {log() {}, warn() {}, error() {}}});
  const constants = {ASSETS_PATH: db.assets, PROJECT_PATH: project, TEMP_PATH: path.join(project, 'temp'), VERDION: '0.4.0'};
  const utils = {log() {}, replaceExt: (p, ext) => p.slice(0, p.lastIndexOf('.')) + ext};
  const modules = new Map();
  function load(filename) {
    filename = path.resolve(filename);
    if (modules.has(filename)) return modules.get(filename).exports;
    if (!within(filename, core) && !parserDependencies.has(filename)) throw Error('不受支持的转换器模块：' + filename);
    const module = {exports: {}}; modules.set(filename, module);
    const req = name => {
      if (name === 'fs') return safeFs;
      if (name === 'path') return path;
      if (name === 'fire-fs') return {ensureDirSync() {}, readFileSync: safeFs.readFileSync, statSync: safeFs.statSync};
      if (name === 'iconv-lite' && filename === path.resolve(packages, 'font-scheme-editor/lib/tables.js')) {
        // DX font tables can be GB18030. The original parser verifies a byte-for-byte round trip.
        const installed = path.join(path.dirname(process.execPath), 'node_modules/npm/node_modules/iconv-lite');
        if (fs.existsSync(installed)) {
          const codec = require(installed);
          return {decode: codec.decode, encode: codec.encode};
        }
        return {
          decode: bytes => new TextDecoder('gb18030', {fatal:true}).decode(bytes),
          encode(text) {
            const script = '[Console]::InputEncoding=[Text.Encoding]::UTF8;' +
              '$s=[Console]::In.ReadToEnd();$b=[Text.Encoding]::GetEncoding(54936).GetBytes($s);' +
              '[Console]::Write([Convert]::ToBase64String($b))';
            const encoded = cp.spawnSync('powershell.exe', ['-NoProfile','-NonInteractive','-Command',script],
              {input:text, encoding:'utf8', windowsHide:true, timeout:10000, maxBuffer:8*1024*1024});
            if (encoded.status !== 0) throw Error('无法校验 GB18030 字体表编码');
            return Buffer.from(encoded.stdout, 'base64');
          }
        };
      }
      if (name === 'util') return {TextDecoder: require('util').TextDecoder};
      if (name === 'crypto') return {createHash: crypto.createHash};
      if (!name.startsWith('.')) throw Error('转换器依赖不受支持：' + name);
      let target = path.resolve(path.dirname(filename), name); if (!target.endsWith('.js')) target += '.js';
      if (target === path.join(core, 'Constants.js')) return constants;
      if (target === path.join(core, 'Utils.js')) return utils;
      return load(target);
    };
    // Preserve original output behavior; add the swallowed exception to diagnostic output.
    const source = fs.readFileSync(filename, 'utf8').replace('Editor.error("parser error", filename)', 'Editor.error("parser error", filename, e.message)');
    const fn = new vm.Script('(function(require,module,exports,__filename,__dirname){' + source + '\n})', {filename}).runInContext(context);
    fn(req, module, module.exports, filename, path.dirname(filename)); return module.exports;
  }
  try {
    load(path.join(core, 'parser', 'ConvertFireToJson.js'))([prefab], 'creator', path.join(project, 'json'), db.uuidmap, 'offline');
  } finally {
    // Some original parsers catch resource errors and continue with incomplete output.
    db.assertNoResourceFailures();
  }
  if (errors.length) throw Error(errors.join('\n'));
  if (output.size !== 1) throw Error('转换器没有生成唯一的预制 JSON');
  const json = [...output.values()][0], parsed = JSON.parse(json);
  if (!parsed.root || !parsed.root.object) throw Error('转换器生成的 JSON 缺少有效根节点');
  return {json, warnings: warnings.concat(db.conflictWarnings()),
    loadedSources: db.loadedSources, loadedMetadata: db.loadedMetadata};
}

function atomicWrite(filename, bytes) {
  const temp = filename + '.tmp.' + crypto.randomBytes(8).toString('hex');
  try {fs.writeFileSync(temp, bytes); fs.renameSync(temp, filename);} finally {if (fs.existsSync(temp)) fs.unlinkSync(temp);}
}
function publish(files) {
  const previous = files.map(([filename]) => {
    if (fs.existsSync(filename) && !fs.statSync(filename).isFile()) throw Error('输出路径不是文件：' + filename);
    return fs.existsSync(filename) ? fs.readFileSync(filename) : null;
  });
  let written = 0;
  try {for (const [filename, bytes] of files) {atomicWrite(filename, bytes); written++;}}
  catch (error) {
    const restoreErrors = [];
    for (let i = written - 1; i >= 0; --i) try {
      if (previous[i] === null) fs.unlinkSync(files[i][0]); else atomicWrite(files[i][0], previous[i]);
    } catch (e) {restoreErrors.push(files[i][0] + ': ' + e.message);}
    throw Error(error.message + (restoreErrors.length ? '\n恢复旧输出失败：' + restoreErrors.join('\n') : ''));
  }
}
function runUnlocked(request, prefab, project, cache) {
  const core = path.join(project, 'packages', 'creator-luacpp-support', 'core');
  const profile = readJson(path.join(project, 'settings', 'creator-luacpp-support.json'));
  if (!profile.path || typeof profile.path !== 'string') throw Error('LuaCpp Support 未配置目标目录');
  const projectProfile = path.join(project, 'project.json');
  const uiSolution = fs.existsSync(projectProfile) ? readJson(projectProfile).ui_solution : undefined;
  // DX resolves relative to the project. The VK exporter concatenates the core path and setting.
  const target = typeof uiSolution === 'string' && uiSolution.trim() === 'hd'
    ? path.resolve(project, profile.path) : path.resolve(core + profile.path);
  if (!fs.existsSync(target) || !fs.statSync(target).isDirectory()) throw Error('客户端目标目录不存在：' + target);
  const compiler = path.join(core, '..', 'bin', 'flatc.exe'), schema = path.join(core, '..', 'CreatorReader.fbs');
  if (!fs.existsSync(compiler) || !fs.existsSync(schema)) throw Error('原 flatc.exe 或 CreatorReader.fbs 不存在');
  const original = fs.readFileSync(prefab);
  if (request.source_hash && hash(original) !== request.source_hash) throw Error('预制已被再次保存，请重新生成');
  const resources = request.creator_resources || process.env.PREFAB_PREVIEW_CREATOR_RESOURCES ||
    'C:\\ProgramData\\cocos\\editors\\Creator\\2.4.9\\resources';
  const defaults = request.defaults || [];
  const db = createOfflineDb(project, resources, defaults, profile.optimizePrefabSave === false ? '' : cache);
  const result = convert(project, prefab, defaults, resources, db);
  if (result.loadedSources.get(prefab) !== hash(original)) throw Error('预制在资源扫描期间已被再次保存，请重新生成');
  const staging = fs.mkdtempSync(path.join(cache, 'job-'));
  if (!within(staging, cache)) throw Error('临时目录无效');
  try {
    const relative = path.relative(path.join(project, 'assets'), prefab);
    const stagedJson = path.join(staging, path.basename(prefab) + '.json'); fs.writeFileSync(stagedJson, result.json);
    const compiled = cp.spawnSync(compiler, ['-b', '-o', staging, schema, stagedJson], {encoding: 'utf8', windowsHide: true,
      timeout: request.compiler_timeout_ms || 30000, maxBuffer: 1024 * 1024});
    if (compiled.status !== 0) throw Error('ccreator 编译失败：' + [compiled.stdout, compiled.stderr, compiled.error && compiled.error.message].filter(Boolean).join('\n'));
    const stagedBinary = path.join(staging, path.basename(prefab) + '.ccreator'), binary = fs.readFileSync(stagedBinary);
    if (binary.length < 8 || binary.toString('ascii', 4, 8) !== 'CCRE') throw Error('生成的二进制缺少 CCRE 标识');
    const jsonPath = path.join(project, 'json', relative + '.json'), binaryPath = path.join(target, relative + '.ccreator');
    for (const [filename, expected] of result.loadedSources) if (hash(fs.readFileSync(filename)) !== expected) throw Error('预制已被再次保存，请重新生成：' + filename);
    for (const [filename, expected] of result.loadedMetadata) {
      let current;
      try {current = hash(fs.readFileSync(filename));} catch (_) {throw metadataChanged(filename);}
      if (current !== expected) throw metadataChanged(filename);
    }
    if (!request.stage_only) {
      const metaPath = prefab + '.meta';
      if (fs.existsSync(metaPath)) {
        const meta = readJson(metaPath); if (meta.importer !== 'prefab' || !meta.uuid) throw Error('预制 .meta 无效：' + metaPath);
      } else {
        const data = JSON.parse(original.toString('utf8')), header = data.find(x => x.__type__ === 'cc.Prefab') || {};
        const meta = {ver: '1.3.2', uuid: crypto.randomUUID(), importer: 'prefab',
          optimizationPolicy: ['AUTO', 'SINGLE_INSTANCE', 'MULTI_INSTANCE'][header.optimizationPolicy || 0] || 'AUTO',
          asyncLoadAssets: !!header.asyncLoadAssets, readonly: !!header.readonly, subMetas: {}};
        try {fs.writeFileSync(metaPath, JSON.stringify(meta, null, 2), {flag: 'wx'});} catch (e) {if (e.code !== 'EEXIST') throw e;}
      }
      fs.mkdirSync(path.dirname(jsonPath), {recursive: true}); fs.mkdirSync(path.dirname(binaryPath), {recursive: true});
      publish([[jsonPath, Buffer.from(result.json)], [binaryPath, binary]]);
      try {
        const timePath = path.join(project, 'temp', 'timeCreatorfiles'); fs.mkdirSync(path.dirname(timePath), {recursive: true});
        const times = fs.existsSync(timePath) ? readJson(timePath) : {}; times[jsonPath] = fs.statSync(jsonPath).mtimeMs;
        atomicWrite(timePath, JSON.stringify(times, null, '\t'));
      } catch (e) {result.warnings.push('输出已生成，增量记录更新失败：' + e.message);}
    }
    return {ok: true, prefab, json_path: jsonPath, binary_path: binaryPath, binary_bytes: binary.length,
      json_sha256: hash(Buffer.from(result.json)), binary_sha256: hash(binary), warnings: result.warnings,
      ...(request.stage_only ? {json: result.json, binary_base64: binary.toString('base64')} : {})};
  } finally {fs.rmSync(staging, {recursive: true, force: true});}
}

function run(request) {
  const prefab = path.resolve(request.prefab), project = projectFor(prefab);
  const cache = path.resolve(request.cache_dir || path.join(require('os').tmpdir(), 'PrefabPreview', 'ccreator'));
  fs.mkdirSync(cache, {recursive: true});
  const lock = path.join(cache, 'project-' + hash(Buffer.from(fs.realpathSync(project).toLowerCase())).slice(0, 24) + '.lock');
  function acquire() {const fd = fs.openSync(lock, 'wx'); try {fs.writeFileSync(fd, JSON.stringify({pid: process.pid}));} finally {fs.closeSync(fd);}}
  try {acquire();} catch (e) {
    if (e.code !== 'EEXIST') throw e;
    const owner = readJson(lock); let alive = true;
    try {process.kill(owner.pid, 0);} catch (probe) {if (probe.code === 'ESRCH') alive = false;}
    if (alive) throw Error('此工程正在另一个工具窗口中生成 ccreator，请稍后重试');
    fs.unlinkSync(lock); acquire();
  }
  try {return runUnlocked(request, prefab, project, cache);} finally {fs.unlinkSync(lock);}
}

module.exports = {run, convert, createOfflineDb, publish, projectFor};
if (require.main === module) {
  let response;
  try {response = run(readJson(process.argv[2]));} catch (error) {response = {ok: false, error: error.message};}
  process.stdout.write(JSON.stringify(response) + '\n');
  process.exitCode = response.ok ? 0 : 1;
}
