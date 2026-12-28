#!/usr/bin/env python3
"""CardputerOS integration test suite.

Runs the real kernel in QEMU (tools/emu/czrun.py) and checks boot, self tests, the
serial shell, the SD card / settings store, the UI (screenshots of the launcher and
of every app), audio output and networking.  Every test reports

  PASS   works
  FAIL   implemented but broken (details + log in build/test-artifacts/)
  SKIP   feature not in the kernel yet (symbol / shell command / czrun option missing)
  ERROR  the test itself crashed

Usage:
  python3 tests/integration/run_all.py                 # uses build/image (build first!)
  python3 tests/integration/run_all.py --build         # build (tools/build.py) then test
  python3 tests/integration/run_all.py -B build/me -k ui,audio   # only tests whose name/area matches
  python3 tests/integration/run_all.py -j1             # one after the other (default: several at once)
  python3 tests/integration/run_all.py --list

With -j N every test runs in a process and an artifact directory of its own, merged at the end.
A test that fails while others run is run once more alone, and the report says so.

Artifacts: build/test-artifacts/  (screenshots *.png, guest logs logs/*.log, audio *.wav,
results.json, results.md).
"""
import argparse
import glob
import importlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
import traceback
from concurrent.futures import ThreadPoolExecutor, as_completed

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import czlib  # noqa: E402
from czlib import ROOT, Skip, Fail, BuildInfo  # noqa: E402


class Ctx:
    def __init__(self, args):
        self.args = args
        self.build_dir = args.build_dir
        self.art = os.path.abspath(args.artifacts)
        os.makedirs(os.path.join(self.art, "logs"), exist_ok=True)
        os.makedirs(os.path.join(self.art, "sd"), exist_ok=True)
        self.info = BuildInfo(self.build_dir)
        self.kernel = self.info.kernel
        self.czrun_help = czlib.czrun_help()
        self.build_result = None
        self._base_sd = None
        self.cache = {}

    # -- feature probes ---------------------------------------------------------
    def czrun_has(self, opt):
        return re.search(r"(^|\s)" + re.escape(opt) + r"\b", self.czrun_help) is not None

    def require_symbols(self, *syms, what=None):
        missing = [s for s in syms if s not in self.info.defined]
        if missing:
            raise Skip(f"{what or 'feature'} not in kernel (missing {', '.join(missing)})")

    def require_cmd(self, *names):
        """Return the first shell command that exists, else SKIP."""
        c = self.info.first_cmd(*names)
        if not c:
            raise Skip(f"no shell command {'/'.join(names)}")
        return c

    # -- resources ------------------------------------------------------------------
    def sd_image(self, name, settings=(), authorized_keys=None, no_music=False, size="256M", extra=(), no_apps=False, models=False):
        """Fresh SD image for a test (FAT32, same layout as a release); extra: (host path, card path) pairs;
        models: with the reading model that a release has (the tests bring small ones of their own)."""
        out = os.path.join(self.art, "sd", name + ".img")
        cmd = [sys.executable, os.path.join(ROOT, "tools", "mkimage.py"), "--emu", "-B", self.build_dir,
               "-o", out, "--size", size]
        for s in settings:
            cmd += ["--set", s]
        if authorized_keys:
            cmd += ["--authorized-keys", authorized_keys]
        if no_music:
            cmd += ["--no-music"]
        if not models:
            cmd += ["--no-models"]
        if no_apps:
            cmd += ["--no-apps"]
        for src, dst in extra:
            cmd += ["--extra", f"{src}={dst}"]
        r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=ROOT)
        if r.returncode != 0:
            raise Fail("mkimage failed: " + r.stdout[-800:])
        return out

    def guest(self, name, sd=None, **kw):
        return czlib.Guest(self.kernel, sd=sd, log_path=os.path.join(self.art, "logs", name + ".log"), **kw)

    def artifact(self, name):
        return os.path.join(self.art, name)


def do_build(build_dir, extra_d=()):
    """Run tools/build.py; returns dict(ok, failed_modules, unresolved, output)."""
    cmd = [sys.executable, os.path.join(ROOT, "tools", "build.py"), "-B", build_dir, "-j4"]
    for d in extra_d:
        cmd += ["-D", d]
    t0 = time.time()
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=ROOT)
    out = r.stdout
    failed = re.findall(r"==== MODULE FAILED: (\S+) ====", out)
    m = re.search(r"UNRESOLVED SYMBOLS[^:]*: (.*)", out)
    unresolved = m.group(1).split() if m else []
    ok = bool(re.search(r"^OK .*kernel8\.img", out, re.M))
    return dict(ok=ok, failed_modules=failed, unresolved=unresolved, output=out, seconds=time.time() - t0)


AREA_ORDER = ["build", "boot", "shell", "python", "sd", "usb", "update", "settings", "ui", "elf", "imu", "camera", "audio", "power", "net", "ipv6", "ssh", "wifi", "bt"]


def load_tests():
    for path in sorted(glob.glob(os.path.join(HERE, "test_*.py"))):
        importlib.import_module(os.path.splitext(os.path.basename(path))[0])
    order = {a: i for i, a in enumerate(AREA_ORDER)}
    return sorted(czlib.TESTS, key=lambda t: order.get(t["area"], len(order)))


def show(res, verbose=False):
    d = res["detail"]
    short = d if len(d) < 400 or verbose else d[:400] + " …"
    print(f"{res['status']:6s} {res['test']:32s} {short}  [{res['seconds']:.1f}s]", flush=True)


def run_unit(args, art, names):
    """Tests in a process of their own, artifacts in art/.par/<first test>, then moved to art."""
    own = os.path.join(art, ".par", names[0])
    shutil.rmtree(own, ignore_errors=True)
    cmd = [sys.executable, os.path.abspath(__file__), "-B", args.build_dir, "-j1", "--artifacts", own,
           "--only", ",".join(names)]
    p = subprocess.run(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    try:
        with open(os.path.join(own, "results.json")) as f:
            res = json.load(f)["results"]
    except OSError:
        res = [dict(test=n, status="ERROR", detail="the test process died: " + p.stdout[-300:], seconds=0.0) for n in names]
    for d, _, files in os.walk(own):
        to = os.path.join(art, os.path.relpath(d, own))
        os.makedirs(to, exist_ok=True)
        for f in files:
            if d != own or f not in ("results.json", "results.md"):
                os.replace(os.path.join(d, f), os.path.join(to, f))
    shutil.rmtree(own, ignore_errors=True)
    return res


def run_parallel(args, art, names):
    """names in order -> results in the same order."""
    last = {}                                   # longest first, by the durations of the last run
    try:
        with open(os.path.join(art, "results.json")) as f:
            last = {x["test"]: x["seconds"] for x in json.load(f)["results"]}
    except (OSError, ValueError, KeyError):
        pass
    units = [[n] for n in names if not n.startswith("update.")]
    upd = [n for n in names if n.startswith("update.")]     # these pass a card image on to each other
    if upd:
        units.append(upd)
    units.sort(key=lambda u: -sum(last.get(n, 20) for n in u))
    got = {}
    with ThreadPoolExecutor(args.jobs) as ex:
        for fut in as_completed([ex.submit(run_unit, args, art, u) for u in units]):
            for res in fut.result():
                got[res["test"]] = res
                show(res, args.verbose)
    for u in units:
        bad = [n for n in u if got[n]["status"] in ("FAIL", "ERROR")]
        if not bad:
            continue
        print(f"again, alone: {', '.join(bad)}", flush=True)
        for res in run_unit(args, art, u):
            if res["test"] in bad:
                if res["status"] == "PASS":
                    res["detail"] += f"  (only alone; with others running: {got[res['test']]['detail'][:200]})"
                got[res["test"]] = res
                show(res, args.verbose)
    shutil.rmtree(os.path.join(art, ".par"), ignore_errors=True)
    return [got[n] for n in names]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-B", "--build-dir", default=os.environ.get("CZ_BUILD", "build/image"))
    ap.add_argument("--build", action="store_true", help="run tools/build.py first")
    ap.add_argument("-k", "--filter", default="", help="comma separated substrings of test name/area")
    ap.add_argument("--artifacts", default="build/test-artifacts")
    ap.add_argument("-j", "--jobs", type=int, default=max(1, min(8, (os.cpu_count() or 2) // 2)),
                    help="tests at once (default: half the CPUs, at most 8)")
    ap.add_argument("--only", default="", help=argparse.SUPPRESS)       # exact names (run_unit)
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--quick", action="store_true", help="skip slow tests (selftest builds, networking)")
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args()
    os.chdir(ROOT)

    tests = load_tests()
    if args.list:
        for t in tests:
            print(f"{t['area']:8s} {t['name']:28s} {t['doc'].splitlines()[0] if t['doc'] else ''}")
        return 0

    build_result = None
    if args.build:
        print(f"building {args.build_dir} ...", flush=True)
        build_result = do_build(args.build_dir)
    ctx = Ctx(args)
    ctx.build_result = build_result
    if not os.path.exists(ctx.kernel):
        print(f"no kernel at {ctx.kernel}: build first (python3 tools/build.py -B {args.build_dir}) or pass --build")
        return 2

    filters = [f.strip() for f in args.filter.split(",") if f.strip()]
    results = []
    t_all = time.time()
    print(f"kernel: {ctx.kernel}  apps: {len(ctx.info.apps)}  shell commands: {len(ctx.info.shell_cmds)}  "
          f"artifacts: {os.path.relpath(ctx.art)}")
    only = args.only.split(",") if args.only else None
    pending = []                                # for -j: "build" tests look at our own build result
    for t in tests:
        full = f"{t['area']}.{t['name']}"
        if only is not None and full not in only:
            continue
        if filters and not any(f in full for f in filters):
            continue
        if args.quick and t["slow"]:
            results.append(dict(test=full, status="SKIP", detail="--quick", seconds=0.0))
            print(f"SKIP   {full:32s} --quick")
            continue
        if args.jobs > 1 and t["area"] != "build":
            pending.append(full)
            continue
        t0 = time.time()
        try:
            detail = t["fn"](ctx) or ""
            status = "PASS"
        except Skip as e:
            status, detail = "SKIP", str(e)
        except Fail as e:
            status, detail = "FAIL", str(e)
        except Exception as e:  # noqa
            status, detail = "ERROR", f"{type(e).__name__}: {e}"
            if args.verbose:
                traceback.print_exc()
            else:
                detail += " | " + traceback.format_exc().strip().splitlines()[-3].strip()
        dt = time.time() - t0
        results.append(dict(test=full, status=status, detail=detail, seconds=round(dt, 1)))
        show(results[-1], args.verbose)

    if pending:
        results += run_parallel(args, ctx.art, pending)

    counts = {s: sum(1 for r in results if r["status"] == s) for s in ("PASS", "FAIL", "SKIP", "ERROR")}
    summary = "  ".join(f"{k} {v}" for k, v in counts.items())
    print(f"\n{summary}   ({time.time() - t_all:.0f}s)")
    report = dict(time=time.strftime("%Y-%m-%d %H:%M:%S"), build_dir=args.build_dir, counts=counts,
                  results=results, apps=ctx.info.apps, shell_cmds=ctx.info.shell_cmds,
                  build=({k: v for k, v in ctx.build_result.items() if k != "output"} if ctx.build_result else None))
    with open(os.path.join(ctx.art, "results.json"), "w") as f:
        json.dump(report, f, indent=1)
    with open(os.path.join(ctx.art, "results.md"), "w") as f:
        f.write(f"# Integration results {report['time']}\n\n{summary}\n\n| test | status | detail |\n|---|---|---|\n")
        for r in results:
            d = r["detail"].replace("|", "\\|").replace("\n", " ")
            f.write(f"| {r['test']} | {r['status']} | {d[:300]} |\n")
    return 1 if counts["FAIL"] or counts["ERROR"] else 0


if __name__ == "__main__":
    sys.exit(main())
