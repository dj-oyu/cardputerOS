"""Check automatic WebGL routes on an idle physical device via czterm."""
import argparse
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
ROUTED = ("default lines es wide zs mrt formats storage uint float uniforms samplers "
          "derivatives instances cube_map arrays materials queries passes").split()
OTHERS = "texnative attachments coverage rgba resize budget stride cube fast native".split()
SHADERS = set(("flat gradient texture discard deriv half float uint bank volume array "
               "gather math hdr div long filter trilinear strip fan quad half_mip layer coord").split())


def check(case, log):
    if case == "sweep":
        rows = re.findall(r"^sweep w=.* calls=(\d+) .* draws=(\d+) bad=0 submits=([1-9]\d*)$",
                          log, re.M)
        if (len(rows) != 36 or "sweep hardware cases=36 failed=0" not in log or
                any(int(draws) != 10 * int(calls) for calls, draws, _ in rows)):
            raise ValueError("missing sweep condition, unexpected route or bad pixels")
        return sum(int(draws) for _, draws, _ in rows)
    if case == "native":
        cases = re.findall(r"^native (\w+) .* draws=10 .* bad=0 zbad=0 cpu_draws=0 .* rc=0$",
                           log, re.M)
        if len(cases) != len(SHADERS) or set(cases) != SHADERS or "native hardware failed=0" not in log:
            raise ValueError("missing shader, scalar fallback or pixel mismatch")
        return 10 * len(cases)
    if case == "stride":
        for width in (150, 152):
            if not re.search(rf"stride {width}x110 frames=10 native=10 .*changed=1 heap=0", log):
                raise ValueError("pitch or heap check failed")
        return 20
    if case == "cube":
        if "cube frames=50 changed=1" not in log or "heap_check=0" not in log:
            raise ValueError("cube rendering or heap check failed")
        return 0
    if case == "fast":
        if "fast hardware cases=16 failed=0" not in log:
            raise ValueError("rectangle or barrier check failed")
        return 0
    if "PASS stage=0" not in log:
        raise ValueError("probe failed")
    if case not in ROUTED:
        return 0
    match = re.search(r"routes native=([1-9]\d*) scalar=0 submits=([1-9]\d*) feedback=(\d+)", log)
    if not match or (case == "es" and int(match[3]) != 2):
        raise ValueError("missing native work or unexpected scalar draw")
    return int(match[1])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port")
    parser.add_argument("--sweep", action="store_true", help="also run 36 forced-path comparisons")
    parser.add_argument("--artifacts", type=Path, required=True)
    args = parser.parse_args()
    args.artifacts.mkdir(parents=True, exist_ok=True)
    cmd = [sys.executable, str(ROOT / "tools/czterm.py")]
    if args.port:
        cmd.extend(["--port", args.port])
    total = failed = 0
    cases = ROUTED + OTHERS + (["sweep"] if args.sweep else [])
    for case in cases:
        command = "webgltest" if case == "default" else "webgltest " + case
        result = subprocess.run(cmd + ["run", command], stdout=subprocess.PIPE,
                                text=True, timeout=90)
        (args.artifacts / (case + ".txt")).write_text(result.stdout, encoding="utf-8")
        try:
            if result.returncode:
                raise ValueError(f"czterm exit {result.returncode}")
            total += check(case, result.stdout)
        except ValueError as error:
            print(case, error)
            failed += 1
    print(f"probes={len(cases)} verified_native_draws={total} failed={failed}")
    return int(bool(failed))


if __name__ == "__main__":
    sys.exit(main())
