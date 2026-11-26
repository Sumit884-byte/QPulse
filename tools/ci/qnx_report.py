#!/usr/bin/env python3
"""Turn the QNX VM test results into a static web page.

    tools/ci/qnx_report.py <results dir> <output dir>

<results dir> is what `tools/qnx-mac/setup.sh test` writes (build/qnx-mac/results):
summary.txt, rc.txt, one <test>.log per test, console.log and build.log. The
output dir gets index.html plus the raw logs under logs/, ready for any static
host. Optional environment: QPULSE_COMMIT, QPULSE_REF, QPULSE_RUN_URL.
Standard library only, so it runs on a bare CI machine.
"""
import datetime
import html
import os
import re
import shutil
import sys
from pathlib import Path

STATUS_CLASS = {"PASS": "pass", "FAIL": "fail", "SKIP": "skip", "INFO": "info"}

# summary.txt label -> log file written by setup.sh
LOG_FOR = {
    "test_priority fixed": "test_priority_fixed",
    "test_priority inherit": "test_priority_inherit",
}

DESCRIPTIONS = {
    "test_pubsub": "Publish/subscribe delivery: in order, no loss.",
    "test_priority_fixed": "Subscriber keeps its priority with the priority-inheritance fix.",
    "test_priority_inherit": "Reproduces priority inversion without the fix (expected).",
    "test_shmem_ring": "Single-producer, single-consumer /dev/shmem ring.",
    "test_ipc_channel": "Named QNX channel: MsgSend/MsgReply with the 48-byte frame.",
    "ipc_benchmark": "Round-trip latency: AF_UNIX vs MsgSend vs shared ring + pulse.",
    "sensor_resmgr": "/dev/sensor0 resource manager: reads, devctl, rate change.",
}


def read(path):
    try:
        return Path(path).read_text(errors="replace")
    except OSError:
        return ""


def parse_summary(text):
    rows = []
    for line in text.splitlines():
        m = re.match(r"\s*(PASS|FAIL|SKIP|INFO)\s+(.*)", line)
        if not m:
            continue
        status, rest = m.groups()
        name, _, detail = rest.partition(":")
        name = re.sub(r"\s*\(.*\)$", "", name.strip())
        if not detail and "(" in rest:
            detail = rest[rest.index("(") + 1:].rstrip(")")
        rows.append((status, name, detail.strip()))
    return rows


def parse_benchmark(text):
    rows = []
    for line in text.splitlines():
        m = re.match(r"(.+?)\s+([\d.]+)\s+([\d.]+)\s+([\d.]+)\s+([\d.]+)\s+([\d.]+)\s*$", line)
        if m and not line.startswith("transport"):
            rows.append((m.group(1).strip(), *map(float, m.groups()[1:])))
    return rows


def qnx_info(console):
    m = re.search(r"CPU:(\S+)\s+Release:(\S+)", console)
    cpus = len(re.findall(r"^Processor\d+:", console, re.M))
    if not m:
        return "QNX under QEMU"
    return f"QNX {m.group(2)} {m.group(1).lower()} under QEMU, {cpus or '?'} vCPU"


def benchmark_html(rows):
    if not rows:
        return ""
    top = max(r[4] for r in rows) or 1  # scale bars to the slowest p99
    out = ['<h2>IPC round-trip latency</h2>',
           '<p class="note">10,000 round trips per transport, 48-byte payload, microseconds. '
           'Bars show p50 (solid) and p99 (light).</p>',
           '<div class="table-wrap"><table class="bench"><thead><tr>'
           '<th>Transport</th><th>min</th><th>p50</th><th>p95</th><th>p99</th><th>max</th>'
           '<th class="barcol">p50 / p99</th></tr></thead><tbody>']
    for name, mn, p50, p95, p99, mx in rows:
        out.append(
            f"<tr><td>{html.escape(name)}</td>"
            + "".join(f'<td class="num">{v:.1f}</td>' for v in (mn, p50, p95, p99, mx))
            + f'<td class="barcol"><div class="bar"><span class="p99" style="width:{p99 / top * 100:.1f}%"></span>'
            f'<span class="p50" style="width:{p50 / top * 100:.1f}%"></span></div></td></tr>')
    out.append("</tbody></table></div>")
    return "\n".join(out)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, dst = Path(sys.argv[1]), Path(sys.argv[2])
    if not src.is_dir():
        sys.exit(f"no results directory: {src}")
    (dst / "logs").mkdir(parents=True, exist_ok=True)

    logs = sorted(p for p in src.glob("*.log"))
    for p in logs:
        shutil.copyfile(p, dst / "logs" / (p.stem + ".txt"))  # .txt: browsers show it inline

    summary = parse_summary(read(src / "summary.txt"))
    console = read(src / "console.log")
    failed = any(s == "FAIL" for s, _, _ in summary)
    if not summary:
        verdict, vclass = "NO RESULTS", "fail"
    elif failed:
        verdict, vclass = "FAILED", "fail"
    else:
        verdict, vclass = "PASSED", "pass"

    commit = os.environ.get("QPULSE_COMMIT", "")
    ref = os.environ.get("QPULSE_REF", "")
    run_url = os.environ.get("QPULSE_RUN_URL", "")
    when = datetime.datetime.fromtimestamp(
        (src / "summary.txt").stat().st_mtime if (src / "summary.txt").exists() else datetime.datetime.now().timestamp(),
        datetime.timezone.utc).strftime("%Y-%m-%d %H:%M UTC")

    meta = [qnx_info(console), when]
    if ref:
        meta.append(html.escape(ref))
    if commit:
        meta.append(f"<code>{html.escape(commit[:7])}</code>")
    if run_url:
        meta.append(f'<a href="{html.escape(run_url)}">CI run</a>')

    rows = []
    for status, name, detail in summary:
        stem = LOG_FOR.get(name, name)
        log = f"logs/{stem}.txt" if (src / f"{stem}.log").exists() else ""
        body = read(src / f"{stem}.log").strip()
        desc = DESCRIPTIONS.get(stem, "")
        rows.append(
            f'<details class="test"><summary><span class="badge {STATUS_CLASS[status]}">{status}</span>'
            f'<span class="name">{html.escape(name)}</span>'
            f'<span class="desc">{html.escape(detail or desc)}</span></summary>'
            + (f'<pre>{html.escape(body)}</pre>' if body else "")
            + (f'<a class="raw" href="{log}">Raw log</a>' if log else "")
            + "</details>")

    others = [p for p in logs if p.stem in ("console", "build")]
    extra = " · ".join(f'<a href="logs/{p.stem}.txt">{p.stem}.log</a>' for p in others)
    passed = sum(1 for s, _, _ in summary if s == "PASS")

    page = TEMPLATE.format(
        verdict=verdict, vclass=vclass,
        counts=f"{passed} of {sum(1 for s, _, _ in summary if s in ('PASS', 'FAIL'))} required tests passed",
        meta=" · ".join(meta),
        tests="\n".join(rows) or '<p class="note">No summary.txt in the results.</p>',
        bench=benchmark_html(parse_benchmark(read(src / "ipc_benchmark.log"))),
        extra=extra)
    (dst / "index.html").write_text(page)
    print(f"report: {dst / 'index.html'} ({verdict})")


TEMPLATE = """<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>QPulse QNX Tests</title>
<style>
:root {{
  --bg: #fafaf9; --fg: #1c1917; --muted: #6b6560; --card: #ffffff; --line: #e7e5e4;
  --pass: #15803d; --pass-bg: #dcfce7; --fail: #b91c1c; --fail-bg: #fee2e2;
  --info: #1d4ed8; --info-bg: #dbeafe; --skip: #57534e; --skip-bg: #e7e5e4;
  --bar: #2563eb; --bar-light: #bfdbfe; --code: #f5f5f4;
}}
@media (prefers-color-scheme: dark) {{
  :root {{
    --bg: #0c0a09; --fg: #f5f5f4; --muted: #a8a29e; --card: #1c1917; --line: #292524;
    --pass: #4ade80; --pass-bg: #14532d; --fail: #f87171; --fail-bg: #7f1d1d;
    --info: #93c5fd; --info-bg: #1e3a8a; --skip: #d6d3d1; --skip-bg: #44403c;
    --bar: #60a5fa; --bar-light: #1e3a8a; --code: #0c0a09;
  }}
}}
* {{ box-sizing: border-box; }}
body {{ margin: 0; background: var(--bg); color: var(--fg);
  font: 15px/1.5 system-ui, -apple-system, "Segoe UI", sans-serif; }}
main {{ max-width: 920px; margin: 0 auto; padding: 32px 16px 64px; }}
h1 {{ font-size: 26px; margin: 0 0 4px; }}
h2 {{ font-size: 18px; margin: 40px 0 8px; }}
a {{ color: var(--info); }}
.meta, .note {{ color: var(--muted); font-size: 14px; }}
.verdict {{ display: flex; align-items: center; gap: 12px; margin: 24px 0 8px; flex-wrap: wrap; }}
.verdict .badge {{ font-size: 16px; padding: 6px 14px; }}
.badge {{ display: inline-block; min-width: 52px; text-align: center; font-weight: 600; font-size: 12px;
  letter-spacing: .04em; padding: 3px 8px; border-radius: 6px; }}
.pass {{ color: var(--pass); background: var(--pass-bg); }}
.fail {{ color: var(--fail); background: var(--fail-bg); }}
.info {{ color: var(--info); background: var(--info-bg); }}
.skip {{ color: var(--skip); background: var(--skip-bg); }}
.test {{ background: var(--card); border: 1px solid var(--line); border-radius: 10px; margin: 8px 0; }}
.test summary {{ display: flex; gap: 12px; align-items: baseline; padding: 12px 14px; cursor: pointer;
  flex-wrap: wrap; list-style: none; }}
.test summary::-webkit-details-marker {{ display: none; }}
.test .name {{ font-weight: 600; font-family: ui-monospace, Menlo, monospace; font-size: 14px; }}
.test .desc {{ color: var(--muted); font-size: 14px; flex: 1 1 240px; }}
.test pre {{ margin: 0 14px 10px; padding: 12px; background: var(--code); border-radius: 8px;
  overflow-x: auto; font-size: 12.5px; line-height: 1.45; }}
.test .raw {{ display: inline-block; margin: 0 14px 12px; font-size: 13px; }}
.table-wrap {{ overflow-x: auto; background: var(--card); border: 1px solid var(--line); border-radius: 10px; }}
table {{ border-collapse: collapse; width: 100%; font-size: 14px; }}
th, td {{ padding: 9px 12px; text-align: left; border-bottom: 1px solid var(--line); white-space: nowrap; }}
tr:last-child td {{ border-bottom: 0; }}
th {{ color: var(--muted); font-weight: 500; font-size: 13px; }}
td.num {{ text-align: right; font-variant-numeric: tabular-nums; }}
.barcol {{ width: 34%; min-width: 140px; }}
.bar {{ position: relative; height: 10px; border-radius: 5px; min-width: 140px; }}
.bar span {{ position: absolute; left: 0; top: 0; bottom: 0; border-radius: 5px; }}
.bar .p99 {{ background: var(--bar-light); }}
.bar .p50 {{ background: var(--bar); }}
footer {{ margin-top: 40px; color: var(--muted); font-size: 13px; }}
code {{ font-family: ui-monospace, Menlo, monospace; font-size: 13px; }}
</style>
</head>
<body>
<main>
<h1>QPulse on QNX SDP 8.0</h1>
<div class="meta">{meta}</div>
<div class="verdict"><span class="badge {vclass}">{verdict}</span><span>{counts}</span></div>

<h2>Tests</h2>
{tests}

{bench}

<footer>
<p>Built with qcc, booted with mkqnximage in QEMU, results read from the serial console.
Timings from an emulated VM are not real-time evidence; pass/fail and priority-inheritance results are.</p>
<p>Full logs: {extra}</p>
</footer>
</main>
</body>
</html>
"""

if __name__ == "__main__":
    main()
