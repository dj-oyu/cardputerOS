"""Read a --oxide -D CZ_OXIDE_METRICS shell.py serial log."""
import re
import sys
from pathlib import Path

log = Path(sys.argv[1]).read_text(errors="replace")
sizes = re.findall(r"build true modules 2 src \d+ js (\d+)", log)
if len(sizes) != 2 or any(int(size) > 4096 for size in sizes):
    raise SystemExit(f"Unexpected standalone smoke bundle sizes: {sizes}")

rows = re.findall(
    r"oxide cache=(\d+) build_us=(\d+) load_us=(\d+) run_us=(\d+) "
    r"peak=(\d+) live=(\d+) fs_live=(\d+)",
    log,
)
# The background job's metrics go to its own log, not to the serial tty.
cases = ["cold", "cached", "storage", "events", "interrupt", "dependency-change"]
if len(rows) != len(cases):
    raise SystemExit(f"Expected {len(cases)} samples, got {len(rows)}")
print("case,cache,build_us,load_us,run_us,peak_bytes,live_bytes,fs_live_bytes")
for case, row in zip(cases, rows):
    cache, build, load, run, peak, live, fs_live = map(int, row)
    print(case, *row, sep=",")
    if cache != int(case == "cached") or not peak or live or fs_live:
        raise SystemExit(f"Unexpected cache state or memory accounting in {case}")
