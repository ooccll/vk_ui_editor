"""Verify tooltip extraction without executing Creator code or replacing the shipped schema."""
import json
from pathlib import Path
import re
import struct
import subprocess

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "tooltip_schema"


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def main():
    engine = OUT / "engine"
    write(engine / "cocos2d" / "sample.js", """
cc.Class({name: 'cc.Sample', properties: {
  direct: {default: 0, tooltip: '定制中文原文'},
  joined: {default: 0, tooltip: '中文' + '拼接'},
  localized: {default: 0, tooltip: CC_DEV && 'i18n:COMPONENT.sample.value'},
  editorTip: {default: 0, tooltip: 'i18n:INSPECTOR.component.script'},
  missing: {default: 0, tooltip: 'i18n:COMPONENT.sample.missing'},
  absent: 0,
  _stored: {default: 0, tooltip: '私有存储说明', formerlySerializedAs: 'oldStored'},
  stored: {get() {return this._stored;}, set(v) {this._stored=v;}}
}});
""")
    write(engine / "editor" / "i18n" / "zh" / "localization.js", """
module.exports = {COMPONENT: {sample: {value: '第一行\\n' + '第二行'}}};
throw new Error('Localization must not execute');
""")
    node = {"position": "位置原文", "rotation": "旋转原文", "scale": "缩放原文", "anchor": "锚点原文",
            "size": "尺寸原文", "color": "颜色原文", "opacity": "透明度原文", "group": "分组原文",
            "name": "名称原文", "active": "激活原文"}
    locale = {"INSPECTOR": {"node": node, "component": {"script": "编辑器原文", "enabled": "启用原文", "header": "标题原文"}}}
    # Match Electron ASAR's pickle header and UTF-8 byte offsets, without an ASAR dependency.
    source = ("let e=" + json.dumps(locale, ensure_ascii=False) + "; e.unused=Editor.isDarwin; module.exports=e;").encode("utf-8")
    entry = {"size": len(source), "offset": "0"}
    for name in reversed("share/i18n/zh/localization.js".split("/")):
        entry = {"files": {name: entry}}
    header_json = json.dumps(entry).encode("utf-8")
    payload = struct.pack("<I", len(header_json)) + header_json
    payload += b"\0" * (-len(payload) % 4)
    header = struct.pack("<I", len(payload)) + payload
    resources = OUT / "resources"
    resources.mkdir(parents=True, exist_ok=True)
    (resources / "app.asar").write_bytes(struct.pack("<II", 4, len(header)) + header + source)
    output = OUT / "schema.h"
    command = ["node", str(ROOT / "tools" / "generate_inspector_schema.js"), str(engine),
               "--creator-resources", str(resources), "--output", str(output)]
    proc = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, encoding="utf-8", check=True)
    text = output.read_text(encoding="utf-8")
    data = json.loads(re.search(r'R"SCHEMA\((.*)\)SCHEMA"', text).group(1))
    fields = {f["name"]: f for f in data["cc.Sample"]["fields"]}
    assert fields["direct"]["tooltip"] == "定制中文原文"
    assert fields["joined"]["tooltip"] == "中文拼接"
    assert fields["localized"]["tooltip"] == "第一行\n第二行"
    assert fields["editorTip"]["tooltip"] == "编辑器原文"
    assert fields["stored"]["tooltip"] == "私有存储说明" and fields["stored"]["aliases"] == ["oldStored"]
    assert "tooltip" not in fields["missing"] and "tooltip" not in fields["absent"]
    assert "COMPONENT.sample.missing" in proc.stderr
    assert "i18n:" not in text
    extra = json.loads(re.search(r'R"TIPS\((.*)\)TIPS"', text).group(1))
    assert extra["cc.Node"]["contentSize"] == "尺寸原文"
    assert extra["cc.Component"]["_enabled"] == "启用原文"
    subprocess.run(command, cwd=ROOT, capture_output=True, check=True)
    assert output.read_text(encoding="utf-8") == text
    print("PASS tooltip extraction: literals, concatenation, locale/ASAR, storage aliases, missing keys, deterministic output")


if __name__ == "__main__":
    main()
