"""Compare cold TypeScript-Go semantic checks on the same QEMU SD image."""
import argparse
import csv
from pathlib import Path
import re
import statistics
import subprocess
import sys
import tempfile

cli = argparse.ArgumentParser()
cli.add_argument("-B", type=Path, required=True)
cli.add_argument("--rounds", type=int, default=3)
args = cli.parse_args()
b = args.B
assert args.rounds > 0
fixtures = {
    "Assign.ts": 'const x: number = "bad";\n',
    "Builtin.ts": 'const n: number = Math.floor(1.2);\n',
    "Bench.ts": ''.join(f'const v{i}: number = {i};\n' for i in range(1000)),
}
modes = ("check-nolib", "check")
runs = [(name, mode) for name in ("Assign.ts", "Builtin.ts") for mode in modes]
for i in range(args.rounds):
    runs.extend(("Bench.ts", mode) for mode in (modes if i % 2 == 0 else modes[::-1]))
with tempfile.TemporaryDirectory(dir=b) as tmp:
    card = Path(tmp) / "check.img"
    cmd = [sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
           "-B", b, "-o", card, "--extra", f"{b}/gen/lib_tamago/probe.bin=probe.bin"]
    for name, text in fixtures.items():
        path = Path(tmp) / name
        path.write_bytes(text.encode())
        cmd.extend(["--extra", f"{path}={name}"])
    subprocess.run(cmd, check=True)
    steps = ["wait boot complete; sleep 1"]
    for name, mode in runs:
        steps.append(rf"serial goprobe {mode} /sd/{name}\n; waitnew G6 total_us=; sleep 0.3")
    steps.append(r"serial cores\n; waitnew jobs running: 0; sleep 0.3")
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img",
                             "--sd", card, "--timeout", "30", "--run", "; ".join(steps)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60 + 30*len(runs))
    log = result.stdout.decode(errors="replace")
    print(log)
    result.check_returncode()

assert "heap check failed" not in log
parts = log.split("goprobe ")[1:]
assert len(parts) == len(runs)
rows = []
for (name, mode), out in zip(runs, parts):
    assert out.startswith(f"{mode} /sd/{name}")
    standard = mode == "check"
    error = name == "Assign.ts" or (name == "Builtin.ts" and not standard)
    assert re.search(rf"G6 core=[123] worker_us=\d+ exit={int(error)}", out), out
    assert re.search(rf"G6 total_us=\d+ status={int(error)}", out), out
    if name == "Assign.ts":
        assert "TS2322 1:7 byte 6 length 1" in out, out
    if name == "Builtin.ts" and not standard:
        assert "Math" in out and "TS" in out, out
    row = dict(name=name, mode=mode)
    for key in ("files", "errors", "globals", "parse_us", "bind_us", "check_us", "elapsed_us",
                "sys", "allocated", "gc", "arena_high", "image", "total_us"):
        row[key] = int(re.search(rf"\b{key}[ =](\d+)", out)[1])
    assert row["files"] == (4 if standard else 1)
    assert (row["globals"] == 0) == standard
    assert row["errors"] == int(error)
    heap = re.search(r"G6 heap (\d+) (\d+) (\d+) (\d+)", out)
    row.update(zip(("initial", "parsed", "bound", "checked"), map(int, heap.groups())))
    rows.append(row)
with (b / "check.csv").open("w", newline="") as f:
    writer = csv.DictWriter(f, fieldnames=rows[0].keys())
    writer.writeheader()
    writer.writerows(rows)
for mode in modes:
    group = [r for r in rows if r["mode"] == mode and r["name"] == "Bench.ts"]
    print(mode, {k: statistics.median(r[k] for r in group) for k in group[0] if k not in ("name", "mode")})
print("G6 semantic checks passed")
