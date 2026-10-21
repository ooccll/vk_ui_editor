"""Check the human-reviewed feature inventory against the actual production discovery result."""
import argparse
import json
from pathlib import Path
import re

ROOT=Path(__file__).resolve().parents[1]


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--report",type=Path,default=ROOT/"tests/out/gui_ai_commands/copy_edit_save_export.json")
    args=parser.parse_args()
    report=json.loads(args.report.read_text(encoding="utf-8"))
    capabilities=next(e["result"]["commands"] for e in report["events"] if e["op"]=="ai-test-call" and "commands" in e["result"])
    actual={c["command"] for c in capabilities}
    text=(ROOT/"doc/AI_COMMANDS.md").read_text(encoding="utf-8")
    inventory=text.split("## 功能覆盖清单",1)[1].split("## 文件与任务边界",1)[0]
    documented=set(re.findall(r"`([a-z_]+\.[a-z_]+)`",inventory))
    assert actual==documented,{"missingCommands":sorted(documented-actual),"missingDocumentation":sorted(actual-documented)}
    assert len(actual)==len(capabilities),"duplicate command identity"
    assert {c["category"] for c in capabilities}=={"nodes","components","documents","workspace","search","view","playback","application","assets","export","atlas"}
    for c in capabilities:
        assert all(key in c for key in ("title","effect","scope","preconditions","result","available")),c
    print(f"PASS feature inventory: {len(actual)} commands, 11 categories")


if __name__=="__main__":
    main()
