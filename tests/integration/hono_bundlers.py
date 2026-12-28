"""Compare on-device bundlers with an identical Hono tree and OS measurement window."""
import argparse
from pathlib import Path
import re
from statistics import median
import sys

cli = argparse.ArgumentParser()
cli.add_argument("--device", action="store_true", required=True)
cli.add_argument("--rounds", type=int, default=6)
args = cli.parse_args()
if args.rounds < 1:
    cli.error("positive number of rounds required")
sys.path.insert(0, str(Path("tools").resolve()))
import czterm

ports = list(czterm.ports())
if len(ports) != 1:
    raise RuntimeError("Connect one Cardputer Zero")
p = czterm.Port(ports[0], 5)


def run(cmd):
    status, out = p.run(cmd)
    print(cmd, status, out, flush=True)
    if status:
        raise RuntimeError(cmd)
    return out


results = {"esbuild": [], "rollup": []}
try:
    run("update status")
    for i in range(args.rounds):
        for name in (list(results) if i % 2 == 0 else reversed(results)):
            log = run("bundlebench " + name)
            wall, peak = map(int, re.search(
                rf"bundlebench {name} wall_us (\d+) heap_delta (\d+) status 0", log).groups())
            if name == "esbuild":
                assert re.search(r"esbuild core=[1-3] worker_us=\d+ exit=0", log)
                size, build = map(int, re.search(
                    r"esbuild modules 25 input 71609 output (\d+) elapsed_us (\d+)", log).groups())
                build += int(re.search(r"esbuild save_us (\d+)", log)[1])
                output = "es.js"
            else:
                size, build = map(int, re.search(r"bundle-ok 25 71609 (\d+) (\d+)", log).groups())
                output = "ru.js"
            verify = run("node /sd/honog7/" + output)
            assert "hono-ok" in verify
            results[name].append((wall, build, peak, size))
    assert "limit 4 of 4 cores" in run("cores")
finally:
    p.close()

for name, rows in results.items():
    for field, col in zip(("wall_us", "build_save_us", "heap_delta", "output_bytes"), zip(*rows)):
        print(name, field, min(col), median(col), max(col))
