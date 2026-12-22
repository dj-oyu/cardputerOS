"""Compare cold TypeScript-Go semantic checks on QEMU or a Cardputer Zero."""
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
cli.add_argument("--device", action="store_true", help="measure files installed under /sd/g6probe via czterm")
cli.add_argument("--port", help="device serial port")
cli.add_argument("--export-fixtures", action="store_true")
args = cli.parse_args()
b = args.B
assert args.rounds > 0
fixtures = {
    "Assign.ts": 'const x: number = "bad";\n',
    "Builtin.ts": 'const n: number = Math.floor(1.2);\n',
    "Bench.ts": ''.join(f'const v{i}: number = {i};\n' for i in range(1000)),
}
if args.export_fixtures:
    target = b / "g6-inputs"
    target.mkdir(parents=True, exist_ok=True)
    for name, text in fixtures.items():
        (target / name).write_bytes(text.encode())
    sys.exit(0)

modes = ("check-nolib", "check")
runs = [(name, mode) for name in ("Assign.ts", "Builtin.ts") for mode in modes]
for i in range(args.rounds):
    runs.extend(("Bench.ts", mode) for mode in (modes if i % 2 == 0 else modes[::-1]))
if args.device:
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
    import czterm
    with (b / "device.log").open("x", encoding="utf-8") as record:
        port = czterm.Port(args.port, 5)

        def command(cmd, expected=0):
            status, out = port.run(" " + cmd, 30)
            print(cmd, out, sep="\n", file=record, flush=True)
            if status != expected or "heap check failed" in out:
                raise RuntimeError(f"{cmd} returned {status}: {out}")
            return out

        try:
            command("update status")
            command("free")
            command("sdinfo")
            for name, mode in runs:
                error = name == "Assign.ts" or (name == "Builtin.ts" and mode == "check-nolib")
                command(f"goprobe {mode} /sd/g6probe/{name}", int(error))
            command("free")
            command("sdinfo")
            assert "jobs running: 0" in command("cores")
        finally:
            port.close()
    log = (b / "device.log").read_text(encoding="utf-8").replace("/sd/g6probe/", "/sd/")
else:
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
with (b / ("device.csv" if args.device else "check.csv")).open("w", newline="") as f:
    writer = csv.DictWriter(f, fieldnames=rows[0].keys())
    writer.writeheader()
    writer.writerows(rows)
for mode in modes:
    group = [r for r in rows if r["mode"] == mode and r["name"] == "Bench.ts"]
    print(mode, {k: statistics.median(r[k] for r in group) for k in group[0] if k not in ("name", "mode")})
print("G6 semantic checks passed")
