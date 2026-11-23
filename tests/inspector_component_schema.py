"""Static metadata extraction across module aliases, mixins and decorators."""
import json
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/component_schema"


def main():
    engine = OUT / "engine"
    units = {
        "base.js": """
const Component = cc.Class({name: 'cc.Component', properties: {_enabled: true}});
module.exports = Component;
""",
        "enum.js": "module.exports = {Mode: cc.Enum({OFF: 0, ON: 1})};",
        "dependency.js": """
const Base = require('./base');
const Dependency = cc.Class({name: 'cc.Dependency', extends: Base,
editor: {menu: 'UI/Dependency', disallowMultiple: true}, properties: {amount: 3}});
module.exports = Dependency;
""",
        "sample.js": """
import Base from './base';
const Mode = require('./enum').Mode;
cc.ShapeMixin = cc.Class({properties: {_size: cc.size(12, 8), _color: cc.Color.WHITE}});
const sampleProperties = {
mode: {default: Mode.ON, type: Mode, notify() {}},
_hidden: {default: 8, serializable: false}, _old: undefined,
_title: {default: '旧字段文字', formerlySerializedAs: '_N$title'},
title: {get() {return this._title;}, set(v) {this._title = v;}},
_ignored: {default: 'runtime', formerlySerializedAs: '_N$ignored', serializable: false},
_amount: 4, amount: {get() {if(this._runtime) return this._runtime.get(); return this._amount;}, set(v){this._amount=v;}},
data: {default: () => [cc.v2(1, 2), cc.v2(3, 4)]}
};
const Sample = cc.Class({name: 'cc.Sample', extends: Base, mixins: [cc.ShapeMixin],
editor: CC_EDITOR && {menu: 'UI/Sample', requireComponent: require('./dependency')}, properties: sampleProperties});
throw new Error('Must not execute engine source');
""",
        "decorated.js": """
import Base from './base';
import Dependency from './dependency';
const Kind = cc.Enum({A: 0, B: 1});
@ccclass('cc.Decorated')
@menu('UI/Decorated')
@requireComponent(Dependency)
@disallowMultiple
export default class Decorated extends Base {
 runtimeOnly = 42;
 @property({serializable: false})
 editorOnly = 9;
 @property
 _kind = Kind.B;
 @property({formerlySerializedAs: '_oldCount'})
 count = 3;
 @property({type: Kind})
 get kind() {return this._kind;}
 set kind(v) {this._kind = v;}
}
""",
    }
    for name, source in units.items():
        file = engine / "cocos2d" / name
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(source, encoding="utf-8")
    output = OUT / "schema.h"
    command = ["node", str(ROOT / "tools/generate_inspector_schema.js"), str(engine), "--output", str(output)]
    subprocess.run(command, cwd=ROOT, check=True, capture_output=True)
    text = output.read_text(encoding="utf-8")
    classes = json.loads(re.search(r'R"SCHEMA\((.*)\)SCHEMA"', text).group(1))
    catalog = json.loads(re.search(r'R"COMPS\((.*)\)COMPS"', text).group(1))
    entries = {c["type"]: c for c in catalog}
    assert set(entries) == {"cc.Sample", "cc.Dependency", "cc.Decorated"}
    assert classes["cc.Sample"]["parent"] == "cc.Component"
    assert classes["cc.Sample"]["requireComponent"] == "cc.Dependency"
    assert classes["cc.Dependency"]["disallowMultiple"]
    defaults = entries["cc.Sample"]["defaults"]
    assert defaults["_enabled"] is True and defaults["_N$mode"] == 1
    assert defaults["_size"]["width"] == 12 and defaults["_color"]["a"] == 255
    assert defaults["data"][1]["x"] == 3 and "_hidden" not in defaults and "_old" not in defaults
    assert defaults["_title"] == defaults["_N$title"] == "旧字段文字"
    assert "_ignored" not in defaults and "_N$ignored" not in defaults
    title_fields = [f for f in classes["cc.Sample"]["fields"] if f["key"] in ("_title", "_N$title")]
    assert len(title_fields) == 1 and title_fields[0]["aliases"] == ["_N$title"]
    amount = next(f for f in classes["cc.Sample"]["fields"] if f["name"] == "amount")
    assert amount["key"] == "_amount"  # Runtime getter paths must not become persisted fields.
    assert entries["cc.Decorated"]["defaults"]["_kind"] == 1
    assert entries["cc.Decorated"]["defaults"]["count"] == entries["cc.Decorated"]["defaults"]["_oldCount"] == 3
    assert classes["cc.Decorated"]["requireComponent"] == "cc.Dependency" and classes["cc.Decorated"]["disallowMultiple"]
    assert "runtimeOnly" not in entries["cc.Decorated"]["defaults"] and "editorOnly" not in entries["cc.Decorated"]["defaults"]
    assert next(f for f in classes["cc.Decorated"]["fields"] if f["name"] == "kind")["enum"] == {"A": 0, "B": 1}
    subprocess.run(command, cwd=ROOT, check=True, capture_output=True)
    assert output.read_text(encoding="utf-8") == text
    (engine / "cocos2d/unknown.js").write_text("""
cc.Class({name: 'cc.Unknown', extends: cc.Component, editor: {menu: 'UI/Unknown'},
properties: {unresolved: {default: createRuntimeValue()}}});
""", encoding="utf-8")
    failure = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, encoding="utf-8")
    assert failure.returncode and "Unresolved serialized component defaults" in failure.stderr
    (engine / "cocos2d/unknown.js").unlink()
    shipped = (ROOT / "gui_imgui/inspector_schema_data.h").read_text(encoding="utf-8")
    shipped_catalog = json.loads(re.search(r'R"COMPS\((.*)\)COMPS"', shipped).group(1))
    shipped_classes = json.loads(re.search(r'R"SCHEMA\((.*)\)SCHEMA"', shipped).group(1))
    shipped_types = {c["type"] for c in shipped_catalog}
    assert len(shipped_types) == 71 and {"cc.Light", "cc.ButtonExt", "cc.Mask", "cc.Camera", "sp.Skeleton", "dragonBones.ArmatureDisplay"} <= shipped_types
    assert not {"cc.Component", "cc.RenderComponent", "cc.Material", "cc.LuaVariable"} & shipped_types
    for ext in ("cc.LayoutExt", "cc.ToggleObject"):
        assert "requireComponent" not in shipped_classes[ext], ext
    assert shipped_classes["cc.Sprite"]["requireComponent"] == "cc.SpriteExt"
    assert all(not f.get('type', '').startswith('.') for c in shipped_classes.values() for f in c['fields'])
    blend = next(f for f in shipped_classes['cc.Sprite']['fields'] if f['name'] == 'srcBlendFactor')
    assert blend['enum']['SRC_ALPHA'] == 770
    button_defaults = next(c["defaults"] for c in shipped_catalog if c["type"] == "cc.Button")
    button_fields = {f["key"]: f for f in shipped_classes["cc.Button"]["fields"]}
    for key, expected in {"duration": 0.1, "zoomScale": 0.9}.items():
        assert button_defaults[key] == button_fields[key]["default"] == expected, key
    particle_defaults = next(c["defaults"] for c in shipped_catalog if c["type"] == "cc.ParticleSystem")
    particle_fields = {f["key"]: f for f in shipped_classes["cc.ParticleSystem"]["fields"]}
    for key, rgba in {"_startColor": (255, 255, 255, 255), "_endColor": (255, 255, 255, 0),
                      "_startColorVar": (0, 0, 0, 0), "_endColorVar": (0, 0, 0, 0)}.items():
        expected = {"__type__": "cc.Color", **dict(zip("rgba", rgba))}
        assert particle_defaults[key] == particle_fields[key]["default"] == expected
    label_defaults = next(c["defaults"] for c in shipped_catalog if c["type"] == "cc.Label")
    assert label_defaults["_string"] == label_defaults["_N$string"] == ""
    label_fields = [f for f in shipped_classes["cc.Label"]["fields"] if f["key"] in ("_string", "_N$string")]
    assert len(label_fields) == 1 and label_fields[0]["aliases"] == ["_N$string"]
    print("PASS component extraction: imports, enums, private/default/notify/historical fields, mixins, decorators, coverage and failure diagnostics")


if __name__ == "__main__":
    main()
