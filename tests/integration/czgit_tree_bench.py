"""Run on a disposable QEMU image, with guest-side timing and host verification."""
import argparse
import json
from pathlib import Path
import re
import sqlite3
import statistics
import subprocess
import sys
import tempfile


def run(*args):
    subprocess.run([sys.executable, *args], check=True)


p = argparse.ArgumentParser()
p.add_argument("-B", type=Path, required=True)
p.add_argument("--groups", type=int, default=8)
p.add_argument("--size", type=int, default=32768)
p.add_argument("--versions", type=int, default=24)
p.add_argument("--label", default="meter")
args = p.parse_args()
b = args.B
out = b / args.label
out.mkdir(exist_ok=True)
run("tools/buildapp.py", "-B", b, "-o", out, "tests/integration/gitmeter")
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    card = root / "meter.img"
    args_sd = ["--extra", f"{out / 'gitmeter.app'}=apps/gitmeter.app"]
    src = Path("services/shell/shell.c").read_bytes().replace(b"\r\n", b"\n")
    data = (src * (1 + args.size // len(src)))[:args.size]
    versions = []
    for i in range(args.versions):
        pos = i * 7919 % len(data)
        data = data[:pos] + f"/* edit {i} */".encode() + data[pos:]
        versions.append(data)
        path = root / f"v{i}"
        path.write_bytes(data)
        args_sd += ["--extra", f"{path}={path.name}"]
    run("tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
        "-B", b, "-o", card, *args_sd)
    steps = (f"wait boot complete; sleep 1; serial gitmeter {args.versions} {args.groups}\\n; "
             "wait METER_DONE; sleep 0.5")
    with (out / "boot.log").open("wb") as log:
        result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img",
                                 "--sd", card, "--timeout", "250", "--run", steps],
                                stdout=log, stderr=subprocess.STDOUT)
    log = (out / "boot.log").read_text(errors="replace")
    assert not result.returncode and "METER_DONE 0" in log, log[-900:]
    path = out / "meter.db"
    path.write_bytes(subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::czvfs.db"]))
    db = sqlite3.connect(path)
    assert db.execute("pragma integrity_check").fetchone() == ("ok",)
    for i, data in enumerate(versions):
        files = dict(db.execute("select path,data from files join blobs using(hash) where rev=?", (-2-i,)))
        assert files.pop("d0/code.c") == data
        assert files == {f"d{k}/f{j}": f"file{k}-{j}\n".encode() for k in range(args.groups) for j in range(8)}
    if db.execute("PRAGMA application_id").fetchone()[0] == 1129994068:
        # Each edit copies exactly the root and d0. Other directory nodes
        # are shared even when an old snapshot is opened after the last.
        assert db.execute("SELECT count(*) FROM dirs").fetchone()[0] == 2 + args.groups + 2 * args.versions
        if args.groups > 1:
            assert db.execute("SELECT count(DISTINCT child) FROM snapshots JOIN edges USING(dir) "
                              "WHERE name='d1'").fetchone() == (1,)
        if args.size >= 8192 and args.versions >= 8:
            assert db.execute("SELECT count(*) FROM rope WHERE refs>1").fetchone()[0] > 0
            assert db.execute("SELECT sum(length(bytes)) FROM rope").fetchone()[0] < sum(map(len, versions))
    times = {}
    for name, usec, size in re.findall(r"MEASURE (\w+) (\d+) (\d+)", log):
        times.setdefault(name, []).append(int(usec))
        if name == "read":
            assert int(size) == len(versions[len(times[name])-1])
    for name in ("save", "add", "commit", "read", "status", "switch", "fsck"):
        assert len(times[name]) == {"switch": 12, "fsck": 1}.get(name, args.versions), name
    medians = {k: statistics.median(v[1:] or v) / 1000 for k, v in times.items()}
    summary = dict(build=(b / "kernel8.buildid").read_text().strip(), bytes=path.stat().st_size, median_ms=medians, groups=args.groups,
                   size=args.size, versions=args.versions, us=times)
    (out / "result.json").write_text(json.dumps(summary, indent=2))
    print(path.stat().st_size, medians)
