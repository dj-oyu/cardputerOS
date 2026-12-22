"""Run on a disposable QEMU image, with guest-side timing and host verification."""
import argparse
import hashlib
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
mode = p.add_mutually_exclusive_group()
mode.add_argument("--range-check", action="store_true")
mode.add_argument("--in-place", action="store_true")
mode.add_argument("--edit", choices=["append", "scatter", "publish"])
p.add_argument("--survey", action="store_true")
p.add_argument("--label", default="meter")
args = p.parse_args()
if (args.in_place or args.range_check or args.edit) and args.size < 32768:
    p.error("range tests require --size >= 32768")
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
        if args.edit and i:
            if args.edit == "scatter":
                for j in range(4):
                    pos = j * 8192 + i * 7919 % 8100
                    data = data[:pos] + bytes([i]) * 16 + data[pos+16:]
            else:
                data += bytes([i]) * 64
        elif args.in_place and i:
            pos = i * 7919 % 32000
            data = data[:pos] + bytes([i]) * 16 + data[pos+16:]
        else:
            data = data[:pos] + f"/* edit {i} */".encode() + data[pos:]
        versions.append(data)
        path = root / f"v{i}"
        path.write_bytes(data)
        args_sd += ["--extra", f"{path}={path.name}"]
    run("tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
        "-B", b, "-o", card, *args_sd)
    extra = " range" if args.range_check else " patch" if args.in_place else ""
    if args.edit:
        extra = " " + args.edit
    if args.survey:
        extra += " survey"
    steps = (f"wait boot complete; sleep 1; serial gitmeter {args.versions} {args.groups}{extra}\\n; "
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
    if db.execute("PRAGMA application_id").fetchone()[0] in (1129994068, 1129994069):
        # Each edit copies exactly the root and d0. Other directory nodes
        # are shared even when an old snapshot is opened after the last.
        assert db.execute("SELECT count(*) FROM dirs").fetchone()[0] == 2 + args.groups + 2 * args.versions
        if args.groups > 1:
            assert db.execute("SELECT count(DISTINCT child) FROM snapshots JOIN edges USING(dir) "
                              "WHERE name='d1'").fetchone() == (1,)
        if args.size >= 8192 and args.versions >= 8:
            assert db.execute("SELECT count(*) FROM rope WHERE refs>1").fetchone()[0] > 0
            assert db.execute("SELECT sum(length(bytes)) FROM rope").fetchone()[0] < sum(map(len, versions))
        assert not db.execute(
            "SELECT 1 FROM rope x WHERE refs<=0 OR refs<>("
            "SELECT count(*) FROM payload WHERE root=x.id)+("
            "SELECT count(*) FROM rope WHERE l=x.id)+(SELECT count(*) FROM rope WHERE r=x.id)"
        ).fetchone()
        for digest, data in db.execute("SELECT hash,data FROM blobs"):
            assert hashlib.sha256(data).hexdigest() == digest, digest
    if args.range_check:
        counts = re.findall(r"payload_read=(\d+).*buffers=(\d+)", log)
        assert len(counts) == 4 and counts[-1][1] == "4096", counts
        assert counts[:3] == [("4096", "4096"), ("4144", "4096"), (str(len(versions[-1])+4144), "4096")], counts
        expected = versions[-1][:8188] + b"\xa5" * 16 + versions[-1][8204:]
        expected = bytearray(expected)
        expected[100:110] = b"01ABCDE789"
        expected[24000:24003] = b"xyz"
        expected = bytes(expected) + bytes(5000) + b"tailsuffix"
        assert db.execute("SELECT hash,data FROM overlay JOIN blobs USING(hash) "
                          "WHERE tree='perf' AND path='d0/code.c'").fetchone() == (
                              hashlib.sha256(expected).hexdigest(), expected)
    times, output_bytes = {}, {}
    for name, usec, size in re.findall(r"MEASURE (\w+) (\d+) (\d+)", log):
        times.setdefault(name, []).append(int(usec))
        output_bytes.setdefault(name, []).append(int(size))
        if name == "read":
            assert int(size) == len(versions[len(times[name])-1])
    for name in ("save", "add", "commit", "read", "status", "switch", "fsck"):
        assert len(times[name]) == {"switch": 12, "fsck": 1}.get(name, args.versions), name
    if args.survey:
        for name in ("pending", "cached", "log", "ls", "diff", "plan",
                     "branch", "attach", "detach", "delete", "grep"):
            assert len(times[name]) == (1 if name in ("pending", "cached", "plan") else 5)
            assert min(output_bytes[name]) > 0 and len(set(output_bytes[name])) == 1, name
        assert output_bytes["cached"] == output_bytes["pending"]
    if args.in_place:
        assert len(times["sample"]) == args.versions-1
    medians = {k: statistics.median(v[1:] or v) / 1000 for k, v in times.items()}
    medians["save_add_commit"] = statistics.median(
        sum(row) for row in zip(times["save"][1:], times["add"][1:], times["commit"][1:])) / 1000
    summary = dict(mode=extra.strip() or "copy", build=(b / "kernel8.buildid").read_text().strip(),
                   bytes=path.stat().st_size, median_ms=medians, groups=args.groups,
                   page_size=db.execute("PRAGMA page_size").fetchone()[0],
                   size=args.size, versions=args.versions, us=times, output_bytes=output_bytes)
    if args.edit:
        summary["probes"] = [dict(read=int(r), write=int(w), buffers=int(n)) for r,w,n in
                             re.findall(r"payload_read=(\d+) payload_write=(\d+).*buffers=(\d+)", log)]
    (out / "result.json").write_text(json.dumps(summary, indent=2))
    print(path.stat().st_size, medians)
