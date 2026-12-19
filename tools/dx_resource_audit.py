"""Run the DX project's audit rules and publish an offline report."""
import argparse
import base64
import gzip
import json
from pathlib import Path
import sys
import tempfile
import time


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("scanner", type=Path)
    parser.add_argument("report", type=Path)
    args = parser.parse_args()
    sys.path.insert(0, str(args.scanner))
    import audit

    audit.REPORT = args.report
    with audit.single_scan():
        started = time.perf_counter()
        previous = audit.previous_snapshot()
        current = audit.snapshot(lambda message: print(message, flush=True))
        current["S"]["compare"] = audit.compare(previous, current)
        template = (args.scanner / "report.template.html").read_text(encoding="utf-8")
        markers = ("{{SNAPSHOT}}", "{{CONNECTION}}", "{{GENERATION_SECONDS}}")
        if any(template.count(marker) != 1 for marker in markers):
            raise ValueError("报告模板的占位符不完整")
        raw = json.dumps(current, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        payload = base64.b64encode(gzip.compress(raw, compresslevel=6, mtime=0)).decode("ascii")
        report = (template.replace(markers[0], payload).replace(markers[1], "")
                  .replace(markers[2], f"{time.perf_counter() - started:.2f}")
                  .replace('id="regenerate"', 'id="regenerate" hidden'))
        with tempfile.NamedTemporaryFile(dir=args.report.parent, prefix=".audit-", suffix=".tmp", delete=False) as file:
            staged = Path(file.name)
        try:
            staged.write_text(report, encoding="utf-8")
            staged.replace(args.report)
        finally:
            staged.unlink(missing_ok=True)
    print(f"已生成报告，共 {len(current['F']):,} 个文件。", flush=True)


if __name__ == "__main__":
    main()
