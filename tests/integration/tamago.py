"""Run the pinned ARM64 probe twice, then try a same-size corrupted copy."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
parser.add_argument("--resident", action="store_true", help="also exercise CZ_POOL_RESIDENT")
args = parser.parse_args()
build = args.B
image = build / "gen/lib_tamago/probe.bin"
with tempfile.TemporaryDirectory(dir=build) as tmp:
    card = Path(tmp) / "go.img"
    corrupt = Path(tmp) / "bad.bin"
    data = bytearray(image.read_bytes())
    data[-1] ^= 1
    corrupt.write_bytes(data)
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", build, "-o", card, "--extra", f"{image}=probe.bin",
                    "--extra", f"{corrupt}=bad.bin"], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial wakeups\n; sleep 0.5",
        r"serial goprobe\n; waitnew G3 heap ok; sleep 0.5",
        r"serial goprobe\n; waitnew G3 heap ok; sleep 0.5",
        r"serial mv /sd/probe.bin /sd/old.bin\n; sleep 0.5",
        r"serial mv /sd/bad.bin /sd/probe.bin\n; sleep 0.5",
        r"serial goprobe\n; waitnew TamaGo image mismatch; sleep 1",
        r"serial mv /sd/probe.bin /sd/rejected.bin\n; sleep 0.5",
        r"serial mv /sd/old.bin /sd/probe.bin\n; sleep 0.5",
        r"serial wakeups\n; sleep 0.5; serial ps -p\n; sleep 0.5",
    ]
    modes = ("worker", "cancel", "parked", "worker") if args.resident else ()
    if args.resident:
        steps.insert(-1, r"serial schedprobe\n; waitnew resident scheduler passed; sleep 0.3; serial cores\n; waitnew jobs running: 0; sleep 0.3")
        steps.insert(-1, r"serial goprobe worker\n; waitnew G3 heap ok; sleep 0.3")
    steps[3:3] = [rf"serial goprobe {mode}\n; waitnew G3 heap ok; sleep 0.3" for mode in modes]
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                             "--sd", card, "--timeout", "20", "--run", "; ".join(steps)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log = result.stdout.decode(errors="replace")
    print(log)
    result.check_returncode()
    if args.resident:
        assert re.search(r'hash_core [123]', log.rsplit("TamaGo image mismatch", 1)[-1])
        assert re.search(r"low ready us [1-9]\d*", log)
        assert re.search(r"resident [123] run [1-9]\d* wait [1-9]\d* paused [1-9]\d* us", log)
        modes += ("worker",)
    assert log.count("G1 starting TamaGo") == 2
    assert len(re.findall(r"G2 hello from TamaGo go\S+ 1\b", log)) == 2 + len(modes)
    stats = re.findall(r"G3 messages 2048 gc (\d+) allocated (\d+) live (\d+)", log)
    assert len(stats) == 2 + modes.count("worker")
    for gc, allocated, live in stats:
        assert int(gc) > 0 and int(allocated) >= 16 << 20 and 0 < int(live) < 1 << 20
    assert log.count("G3 timer ok") == len(stats)
    assert len(re.findall(r"G3 exit=0 yields=32 switches=32 rounds=32 sleeps=[1-9]\d*", log)) == 2
    assert log.count("G3 heap ok") == 2 + len(modes)
    rows = re.findall(r"G35 core=([123]) irq=([1-9]\d*) paused=1 resumed=(\d) compute=([a-f0-9]+) "
                      r"requests=[1-9]\d* yields=(\d+) sleeps=(\d+) exit=(\d+)", log)
    assert len(rows) == len(modes)
    for mode, (core, irq, resumed, mask, points, sleeps, code) in zip(modes, rows):
        assert int(mask, 16) and not int(mask, 16) & (1 | 1 << int(core))
        assert int(resumed) == (mode != "parked")
        if mode == "worker":
            assert code == "0" and points == "32" and int(sleeps) > 0
        else:
            assert code == "130" and 0 < int(points) < 32
    assert "TamaGo image mismatch" in log
    assert "PPID" in log and "goprobe" not in log.rsplit("PPID", 1)[-1]
    print("TamaGo G1-G3.5 passed" if modes else "TamaGo G1-G3 passed")
