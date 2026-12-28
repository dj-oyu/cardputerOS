"""Run after copying the staged Hono tree and its bundle to /sd/honog7."""
import argparse
from pathlib import Path
import re
import statistics
import sys

cli = argparse.ArgumentParser()
cli.add_argument("--rounds", type=int, default=30)
cli.add_argument("--device", action="store_true", required=True)
args = cli.parse_args()
if args.rounds < 1:
    cli.error("positive number of rounds required")
sys.path.insert(0, str(Path("tools").resolve()))
import czterm

ports = list(czterm.ports())
if len(ports) != 1:
    raise RuntimeError("Connect one Cardputer Zero")
p = czterm.Port(ports[0], 5)
samples = {"main": [], "packed": []}
try:
    for i in range(args.rounds):
        for name in (list(samples) if i % 2 == 0 else reversed(samples)):
            status, out = p.run(f"node /sd/honog7/{name}.js")
            match = re.search(r"hono-ok (\d+) (\d+) (\d+) (\d+)", out)
            if status or not match:
                raise RuntimeError(out)
            data = tuple(map(int, match.groups()))
            print(i, name, *data, flush=True)
            samples[name].append(data)
finally:
    p.close()
for name, rows in samples.items():
    for field, col in zip(("listen_us", "rss", "listen_peak", "response_peak"), zip(*rows)):
        print(name, field, min(col), statistics.median(col), max(col), statistics.mean(col))
