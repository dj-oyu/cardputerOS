#!/usr/bin/env python3
"""Runs the host unit tests (tests/host/<name>/run.sh), several at the same time.

  python3 tests/host/run_all.py [NAME...]        all of them, or some
      -j N            at a time (default: half of the cores, 6 at most)
      --shard I/N     the I-th of N parts that take about as long as each other (CI: a machine for each)
      --without A,B   all but these
      --list          only says which, and about how long they take

What a suite says is in build/hosttest/<name>.txt, and on the screen if it fails.  `make hosttest` runs this.
"""
import argparse
import os
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
OUT = os.path.join(ROOT, "build", "hosttest")

# About how many seconds a suite takes on four cores: only for a fair --shard and to start the long ones first.
SECONDS = {"kernel": 226, "chimera": 198, "tgl": 141, "web": 125, "tls": 101, "v3d": 85, "nn": 78, "display": 70, "music": 56,
           "sched": 40, "side": 20, "shell": 38, "storage": 38, "tailscale": 22, "bt": 20, "webgl_stage": 19, "term": 17,
           "crypto": 13, "vc": 13, "czgit": 10, "wifi": 10}
OTHER = 5
# These measure time in the emulator: nothing else runs meanwhile.
ALONE = {"kernel"}


def seconds(name):
    return SECONDS.get(name, OTHER)


def suites():
    return sorted(d for d in os.listdir(HERE) if os.path.isfile(os.path.join(HERE, d, "run.sh")))


def shard(names, i, n):
    parts = [[] for _ in range(n)]
    for name in sorted(names, key=lambda s: (-seconds(s), s)):
        min(parts, key=lambda p: sum(map(seconds, p))).append(name)
    return parts[i - 1]


def run(name, limit):
    script = os.path.join(HERE, name, "run.sh")
    log = os.path.join(OUT, name + ".txt")
    t0 = time.monotonic()
    with open(log, "wb") as f:
        try:
            rc = subprocess.run([script] if os.access(script, os.X_OK) else ["sh", script], cwd=ROOT, stdin=subprocess.DEVNULL,
                                stdout=f, stderr=subprocess.STDOUT, timeout=limit).returncode
        except subprocess.TimeoutExpired:
            rc = f"still running after {limit} s"
    return rc, time.monotonic() - t0, log


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("names", nargs="*")
    ap.add_argument("-j", type=int, default=max(1, min(6, (os.cpu_count() or 2) // 2)))
    ap.add_argument("--shard", default="1/1")
    ap.add_argument("--without", default="")
    ap.add_argument("--timeout", type=int, default=1200, help="seconds for one suite")
    ap.add_argument("--list", action="store_true")
    a = ap.parse_args()
    have = suites()
    without = [s for s in a.without.split(",") if s]
    unknown = [s for s in a.names + without if s not in have]
    if unknown:
        ap.error("no such suite: " + " ".join(unknown))
    i, n = map(int, a.shard.split("/"))
    if not 1 <= i <= n:
        ap.error("--shard I/N")
    names = shard([s for s in a.names or have if s not in without], i, n)
    if a.list:
        for s in names:
            print(f"{seconds(s):4d} s  {s}")
        return 0
    if not names:
        ap.error("nothing to run")

    os.makedirs(OUT, exist_ok=True)
    lock = threading.Lock()
    failed = []
    t0 = time.monotonic()

    def work(todo):
        while True:
            with lock:
                if not todo:
                    return
                name = todo.pop(0)
            rc, took, log = run(name, a.timeout)
            with lock:
                print(f"{'ok  ' if rc == 0 else 'FAIL'} {name} ({took:.0f} s)", flush=True)
                if rc != 0:
                    failed.append(name)
                    with open(log, encoding="utf-8", errors="replace") as f:
                        lines = f.read().splitlines()
                    print(f"---- {name}: {rc}; the end of {os.path.relpath(log, ROOT)}")
                    print("\n".join(lines[-80:]) + "\n----", flush=True)

    for todo, j in ([s for s in names if s in ALONE], 1), ([s for s in names if s not in ALONE], a.j):
        threads = [threading.Thread(target=work, args=(todo,)) for _ in range(j)]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
    print(f"{len(names)} suites, {len(failed)} failed{': ' + ' '.join(sorted(failed)) if failed else ''} ({time.monotonic() - t0:.0f} s)")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.stdout.reconfigure(errors="replace")
    sys.exit(main())
