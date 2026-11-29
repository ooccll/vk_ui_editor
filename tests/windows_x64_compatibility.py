"""Audit shipped machine code for accidental native-CPU instructions.

Run after build.cmd and gui_imgui/build.cmd. Requires GNU objdump on PATH or
specified with --objdump. Checks the executables and their FreeType
archives, so a stale native library cannot silently bypass the release check.
This is a CPU baseline audit, not a replacement for testing on Windows 10.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess


ROOT = Path(__file__).resolve().parents[1]
DEFAULT_ARTIFACTS = (
    ROOT / "gui_imgui/build/vk_ui_editor.exe",
    ROOT / "gui_imgui/build/libfreetype.a",
    ROOT / "prefab_preview_c++.exe",
    ROOT / "build/libfreetype.a",
)
# Scalar extensions and legacy-encoded SIMD above the x64 SSE2 baseline.
# VEX/EVEX encodings (AVX and successors) are detected separately by bytes.
# Exclude TZCNT: LLVM also uses its REP BSF encoding in baseline builds where
# BSF is equivalent, including a zero-input check when needed. On older CPUs
# that encoding executes as BSF rather than raising an illegal instruction.
# https://github.com/llvm/llvm-project/issues/122004
EXTENSIONS = set("""
addsubpd addsubps haddpd haddps hsubpd hsubps lddqu movddup movshdup movsldup
pabsb pabsw pabsd palignr phaddw phaddd phaddsw phsubw phsubd phsubsw
pmaddubsw pmulhrsw pshufb psignb psignw psignd
blendpd blendps blendvpd blendvps dppd dpps extractps insertps movntdqa mpsadbw
packusdw pblendvb pblendw pcmpeqq pextrb pextrd pextrq phminposuw pinsrb pinsrd
pinsrq pmaxsb pmaxsd pmaxuw pmaxud pminsb pminsd pminuw pminud pmovsxbd
pmovsxbq pmovsxbw pmovsxdq pmovsxwd pmovsxwq pmovzxbd pmovzxbq pmovzxbw
pmovzxdq pmovzxwd pmovzxwq pmuldq pmulld ptest roundpd roundps roundsd roundss
crc32 pcmpestri pcmpestrm pcmpgtq pcmpistri pcmpistrm popcnt lzcnt
aesdec aesdeclast aesenc aesenclast aesimc aeskeygenassist pclmulqdq
andn bextr blsi blsmsk blsr bzhi mulx pdep pext rorx sarx shlx shrx adcx adox
rdrand rdseed movbe sha1msg1 sha1msg2 sha1nexte sha1rnds4 sha256msg1 sha256msg2
sha256rnds2
""".split())
INSTRUCTION = re.compile(r"^\s*([0-9a-f]+):\s+((?:[0-9a-f]{2}\s+)+)\s*([a-z][a-z0-9]+)\b")


def audit(objdump, path):
    if not path.is_file():
        raise RuntimeError(f"Build artifact missing: {path}")
    process = subprocess.run(
        [objdump, "-d", "--wide", "--insn-width=16", str(path)],
        capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=90,
    )
    if process.returncode:
        raise RuntimeError(process.stderr)
    instructions = failures = 0
    examples = []
    for line in process.stdout.splitlines():
        match = INSTRUCTION.match(line)
        if not match:
            continue
        instructions += 1
        first_byte = match[2].split()[0]
        if first_byte in ("c4", "c5", "62") or match[3] in EXTENSIONS:
            failures += 1
            if len(examples) < 8:
                examples.append(line.strip())
    if not instructions:
        raise RuntimeError(f"No instructions decoded: {path}")
    print(f"{path.name}: instructions={instructions}, above_baseline={failures}")
    if failures:
        raise RuntimeError(f"Nonportable instructions in {path}:\n" + "\n".join(examples))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("artifacts", nargs="*", type=Path, default=DEFAULT_ARTIFACTS)
    parser.add_argument("--objdump", metavar="PATH",
                        help="GNU objdump executable (defaults to objdump on PATH)")
    args = parser.parse_args()
    objdump_name = args.objdump or "objdump"
    objdump = shutil.which(objdump_name)
    if objdump is None:
        parser.error(f"GNU objdump not found: {objdump_name}. Add it to PATH or pass --objdump.")
    for path in args.artifacts:
        audit(objdump, path)
    print("PASS: no checked instructions requiring a newer CPU than the x64/SSE2 baseline.")


if __name__ == "__main__":
    main()
