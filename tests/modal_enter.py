"""Build/run the shared dialog keyboard tests with the actual ImGui core."""
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/modal_enter"
OUT.mkdir(parents=True, exist_ok=True)
exe = OUT / "modal_enter_test.exe"
command = ["zig", "c++", "-target", "x86_64-windows-gnu", "-mcpu=baseline", "-std=c++17", "-O0",
           "-Igui_imgui", "-Ithird_party/imgui", "tests/modal_enter_test.cpp"]
command += ["third_party/imgui/" + name + ".cpp" for name in ("imgui", "imgui_draw", "imgui_tables", "imgui_widgets")]
subprocess.run(command + ["-luser32", "-limm32", "-lgdi32", "-o", str(exe)], cwd=ROOT, check=True, timeout=180)
subprocess.run([str(exe)], cwd=ROOT, check=True, timeout=30)
