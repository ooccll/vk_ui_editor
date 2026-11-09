"""Opt-in: three short native Skill turns per provider in isolated workspaces.

Uses current CLI credentials. Grok gets a temporary home with a copy of its
config and a user Skill, because untrusted project Skills are not advertised.
No credentials are printed, and the temporary home is removed on exit.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import uuid

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--provider", choices=("kscc", "codex", "grok"))
    args = parser.parse_args()
    out = ROOT / "tests/out"
    out.mkdir(parents=True, exist_ok=True)
    for provider in ([args.provider] if args.provider else ("kscc", "codex", "grok")):
        work = out / "slash_live" / (provider + "-" + uuid.uuid4().hex[:10])
        work.mkdir(parents=True)
        subprocess.run(["git", "init", "--quiet", str(work)], check=True)
        marker = "SLASH_" + uuid.uuid4().hex[:12]
        skill_text = ("---\nname: prefab-slash-probe\ndescription: Isolated slash invocation test\n---\n"
                      f"Reply exactly with {marker} followed by PLAN if currently in native plan mode, otherwise EXECUTE. "
                      "No tool calls, no file writes, no implementation.\n")
        with tempfile.TemporaryDirectory(prefix="slash-home-", dir=out) as temporary:
            isolated = Path(temporary).resolve()
            isolated.relative_to(out.resolve())
            env = dict(os.environ)
            if provider == "grok":
                configured_home = Path(os.environ.get("GROK_HOME", str(Path.home() / ".grok")))
                shutil.copyfile(configured_home / "config.toml", isolated / "config.toml")
                env["GROK_HOME"] = str(isolated)
                skill = isolated / "skills/prefab-slash-probe/SKILL.md"
            else:
                skill = work / (".claude" if provider == "kscc" else ".agents") / "skills/prefab-slash-probe/SKILL.md"
            skill.parent.mkdir(parents=True)
            skill.write_text(skill_text, encoding="utf-8")
            subprocess.run([str(out / "ai_slash_live_test.exe"), provider, marker], cwd=work, env=env,
                           timeout=460, check=True)


if __name__ == "__main__":
    main()
