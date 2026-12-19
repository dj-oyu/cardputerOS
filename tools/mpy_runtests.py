#!/usr/bin/env python3
"""Run MicroPython's own test suite on CardputerOS (QEMU) and compare with the
expected output, like upstream tests/run-tests.py does for a board.

Usually started through `python3 tools/micropython.py test [options]`, which
extracts the tests of the pinned release first.

  * test files go onto a fresh SD image (/sd/t/<dir>/...); every test runs in
    a fresh interpreter: `python <test>.py` from the CardputerOS shell;
  * expected output: <test>.py.exp when upstream ships one.  Most tests have
    none: upstream compares them with CPython's output.  That means running the
    downloaded test files on THIS machine, so it is opt-in: --cpython runs them
    with the host python3 (-I -BS, cached per test content); without it those
    tests are skipped;
  * a test printing just "SKIP" is skipped (missing feature), as upstream;
  * lib/python/tests/expectations.txt lists tests that are skipped on
    purpose or known to fail (with the reason): the run fails only on NEW
    failures, and reports known failures that pass again.

Options:
  --tests DIR        upstream tests/ directory (from `micropython.py fetch-tests`)
  -k KERNEL          kernel8.img (default build/image/kernel8.img, built if missing)
  -d DIRS            comma separated test dirs (default: basics,float,micropython,misc,
                     extmod,unicode,import,io,stress)
  -i REGEX           only tests whose path matches; -e REGEX excludes
  -j N               parallel QEMU instances (default 4)
  --timeout S        per test (default 60)
  --cpython          also run tests without a .exp file, expecting the output of the
                     host CPython; this EXECUTES the upstream test files on the host
  --list             print the selected tests and exit
Results: build/mptest/<version>/results.json and failed/<test>.{out,exp}.
"""
import argparse
import difflib
import hashlib
import json
import os
import queue
import re
import shutil
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests", "integration"))
import czlib  # noqa: E402

DEFAULT_DIRS = "basics,float,micropython,misc,extmod,unicode,import,io,stress"
EXPECTATIONS = os.path.join(ROOT, "lib", "python", "tests", "expectations.txt")
GUEST_LOCK = threading.Lock()
OUT = sys.stdout     # czlib swaps sys.stdout while starting/stopping a guest
# kernel log lines on the console (e.g. "[    5.01] I diag: ..."), possibly in the middle of
# a line of test output: removed with their newline
RE_LOG = re.compile(r"\[\s*\d+\.\d{6}\] [EWID] [^\n]*\n?")


def load_expectations():
    """lines: `<dir>/<test>.py  skip|xfail  reason`"""
    exp = {}
    try:
        with open(EXPECTATIONS) as f:
            for line in f:
                line = line.split("#", 1)[0].strip()
                if not line:
                    continue
                parts = line.split(None, 2)
                if len(parts) < 2 or parts[1] not in ("skip", "xfail"):
                    raise SystemExit(f"{EXPECTATIONS}: bad line: {line}")
                exp[parts[0]] = (parts[1], parts[2] if len(parts) > 2 else "")
    except FileNotFoundError:
        pass
    return exp


def select_tests(tests_dir, dirs, inc, exc):
    out = []
    for d in dirs:
        base = os.path.join(tests_dir, d)
        if not os.path.isdir(base):
            continue
        for fn in sorted(os.listdir(base)):
            if not fn.endswith(".py"):
                continue
            rel = f"{d}/{fn}"
            if inc and not re.search(inc, rel):
                continue
            if exc and re.search(exc, rel):
                continue
            out.append(rel)
    return out


def auto_skip(tests_dir, rel):
    """Tests that cannot run here for reasons upstream run-tests.py also handles."""
    with open(os.path.join(tests_dir, rel), "rb") as f:
        src = f.read()
    if re.search(rb"^\s*import unittest|^\s*from unittest", src, re.M):
        return "needs unittest (micropython-lib)"
    if rel.endswith("_native.py") or b"@micropython.native" in src or b"@micropython.viper" in src:
        return "native/viper emitter (none for AArch64)"
    if b"@micropython.asm_" in src:
        return "inline assembler"
    if rel.startswith("micropython/") and "thread" in rel:
        return "_thread"
    return None


# ------------------------------------------------------ regex-output tests
def regex_output_tests(tests_dir):
    """`tests_with_regex_output` of upstream run-tests.py, read with ast (not run)."""
    import ast
    path = os.path.join(tests_dir, "run-tests.py")
    try:
        tree = ast.parse(open(path).read(), path)
    except (OSError, SyntaxError):
        return set()
    for node in ast.walk(tree):
        if (isinstance(node, ast.Assign) and len(node.targets) == 1
                and isinstance(node.targets[0], ast.Name) and node.targets[0].id == "tests_with_regex_output"):
            return {c.value for c in ast.walk(node.value)
                    if isinstance(c, ast.Constant) and isinstance(c.value, str) and c.value.endswith(".py")}
    return set()


def convert_regex_escapes(line):
    """As upstream: .exp lines are regexes where only '\\' escapes are special."""
    cs, escape = [], False
    for c in str(line, "utf8"):
        if escape:
            escape = False
            cs.append(c)
        elif c == "\\":
            escape = True
        elif c in "()[]{}.*+^$":
            cs.append("\\" + c)
        else:
            cs.append(c)
    if cs and cs[-1] == "\n":
        cs[-1] = "\r*\n"
    return bytes("".join(cs), "utf8")


def apply_regex_exp(out, exp):
    """upstream run-tests.py: rewrite output lines that match the .exp regexes
    (and "########" = any number of lines) so a plain comparison follows."""
    lines_exp = []
    for line in exp.splitlines(keepends=True):
        if line == b"########\n":
            lines_exp.append((line,))
        else:
            lines_exp.append((line, re.compile(convert_regex_escapes(line))))
    lines_mupy = [line + b"\n" for line in out.split(b"\n")]
    if out.endswith(b"\n"):
        lines_mupy = lines_mupy[:-1]
    i_mupy = 0
    for i in range(len(lines_exp)):
        if i_mupy >= len(lines_mupy):
            break
        if lines_exp[i][0] == b"########\n":
            line_exp = lines_exp[i + 1]
            skip = 0
            while i_mupy + skip < len(lines_mupy) and not line_exp[1].match(lines_mupy[i_mupy + skip]):
                skip += 1
            if i_mupy + skip >= len(lines_mupy):
                lines_mupy[i_mupy] = b"######## FAIL\n"
                break
            del lines_mupy[i_mupy:i_mupy + skip]
            lines_mupy.insert(i_mupy, b"########\n")
            i_mupy += 1
        else:
            if lines_exp[i][1].match(lines_mupy[i_mupy]):
                lines_mupy[i_mupy] = lines_exp[i][0]
            i_mupy += 1
    return b"".join(lines_mupy)


# ------------------------------------------------------------------ expected
def expected_output(tests_dir, rel, cache_dir, use_cpython):
    path = os.path.join(tests_dir, rel)
    exp = path + ".exp"
    if os.path.isfile(exp):
        with open(exp, "rb") as f:
            return f.read().replace(b"\r\n", b"\n")
    if not use_cpython:
        return None
    with open(path, "rb") as f:
        key = hashlib.sha256(f.read()).hexdigest()[:20]
    cache = os.path.join(cache_dir, rel.replace("/", "__") + "." + key + ".cpy")
    if os.path.exists(cache):
        with open(cache, "rb") as f:
            return f.read()
    try:
        out = subprocess.check_output([sys.executable, "-I", "-BS", os.path.abspath(path)],
                                      cwd=os.path.dirname(path), stderr=subprocess.STDOUT, timeout=60)
    except subprocess.CalledProcessError as e:
        out = b"CPYTHON3 CRASH:\n" + e.output
    except subprocess.TimeoutExpired:
        out = b"CPYTHON3 TIMEOUT\n"
    out = out.replace(b"\r\n", b"\n")
    os.makedirs(cache_dir, exist_ok=True)
    with open(cache, "wb") as f:
        f.write(out)
    return out


# ------------------------------------------------------------------- guests
class Runner:
    def __init__(self, kernel, sd_master, wid, art, timeout):
        self.kernel, self.sd_master, self.wid, self.art = kernel, sd_master, wid, art
        self.timeout = timeout
        self.g = None
        self.cwd = None

    def start(self):
        img = os.path.join(self.art, f"sd-{self.wid}.img")
        shutil.copyfile(self.sd_master, img)
        with GUEST_LOCK:     # czlib patches argparse/sys.argv while creating a Guest
            self.g = czlib.Guest(self.kernel, sd=img, log_path=os.path.join(self.art, f"guest-{self.wid}.log"))
            self.raw = []
            self.g.emu._reader = self._raw_reader     # keep CR bytes (czrun's log drops them)
            self.g.start()
        self.g.boot(20)
        self.g.wait_quiet(0.8, 8)
        self.cwd = None
        m = self.g.mark()
        self.g.serial("\n")
        if not self.g.wait(r"\$ ", 5, start=m):
            raise RuntimeError("no shell prompt")

    def _raw_reader(self):
        import codecs
        emu = self.g.emu
        dec = codecs.getincrementaldecoder("utf-8")("surrogateescape")
        while True:
            ch = emu.proc.stdout.read1(4096) if hasattr(emu.proc.stdout, "read1") else emu.proc.stdout.read(1)
            if not ch:
                break
            text = dec.decode(ch)
            with emu.log_lock:
                self.raw.append(text)
                emu.log += text.replace("\r", "")

    def raw_mark(self):
        with self.g.emu.log_lock:
            self.raw = ["".join(self.raw)]
            return len(self.raw[0])

    def raw_since(self, mark):
        with self.g.emu.log_lock:
            return "".join(self.raw)[mark:]

    def stop(self):
        if self.g:
            with GUEST_LOCK:     # Guest.stop() swaps sys.stdout too
                self.g.stop()
            self.g = None

    def run(self, rel):
        """Returns (status, output bytes); status: ok | timeout | crash."""
        if not self.g or not self.g.alive() or self.g.faulted():
            self.stop()
            self.start()
        d, fn = rel.rsplit("/", 1)
        pre = "" if self.cwd == d else f"cd /sd/t/{d}; "
        self.cwd = d
        m = self.g.mark()
        rm = self.raw_mark()
        # absolute path: tracebacks show it, as with upstream run-tests.py
        self.g.serial(f"{pre}echo @@S; python /sd/t/{rel}; echo @@E$?@@\n")
        mt = self.g.wait(r"@@E(\d+)@@", self.timeout, start=m)
        status = "ok"
        if not mt:
            if self.g.faulted() or not self.g.alive():
                out = self.g.since(m)
                self.stop()
                return "crash", out.encode("utf-8", "replace")
            self.g.serial("\x03")
            mt = self.g.wait(r"@@E(\d+)@@", 10, start=m)
            status = "timeout"
            if not mt:
                self.stop()
                return "timeout", b""
        time.sleep(0.02)
        text = self.raw_since(rm)
        ms = re.search(r"(?m)^@@S\r?\n", text)
        e = text.rfind("@@E")
        body = text[ms.end():e] if ms else text[:e]
        body = body.replace("\r\n", "\n")
        body = RE_LOG.sub("", body)
        if self.g.faulted():
            self.stop()
            status = "crash"
        return status, body.encode("utf-8", "surrogateescape")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--tests", required=True)
    ap.add_argument("-k", "--kernel", default=os.path.join(ROOT, "build", "image", "kernel8.img"))
    ap.add_argument("-d", "--dirs", default=DEFAULT_DIRS)
    ap.add_argument("-i", "--include", default="")
    ap.add_argument("-e", "--exclude", default="")
    ap.add_argument("-j", "--jobs", type=int, default=4)
    ap.add_argument("--timeout", type=float, default=60)
    ap.add_argument("--cpython", action="store_true")
    ap.add_argument("--list", action="store_true")
    a = ap.parse_args()

    tests_dir = os.path.abspath(a.tests)
    version = os.path.basename(os.path.dirname(tests_dir))
    work = os.path.join(ROOT, "build", "mptest", version)
    art = os.path.join(work, "run")
    os.makedirs(art, exist_ok=True)
    dirs = [d for d in a.dirs.split(",") if d]
    tests = select_tests(tests_dir, dirs, a.include, a.exclude)
    expectations = load_expectations()
    if a.list:
        for t in tests:
            print(t)
        return 0

    if not os.path.exists(a.kernel):
        subprocess.check_call([sys.executable, os.path.join(ROOT, "tools", "build.py"), "-B",
                               os.path.dirname(a.kernel)])

    # plan: skip / expected output
    plan, results = [], {}
    cache_dir = os.path.join(work, "cpython")
    for rel in tests:
        e = expectations.get(rel)
        if e and e[0] == "skip":
            results[rel] = {"result": "skip", "why": e[1]}
            continue
        why = auto_skip(tests_dir, rel)
        if why:
            results[rel] = {"result": "skip", "why": why}
            continue
        exp = expected_output(tests_dir, rel, cache_dir, a.cpython)
        if exp is None:
            results[rel] = {"result": "skip", "why": "no .exp file (needs --cpython)"}
            continue
        if exp.startswith(b"CPYTHON3 CRASH") or exp.startswith(b"CPYTHON3 TIMEOUT"):
            results[rel] = {"result": "skip", "why": "CPython cannot run it"}
            continue
        plan.append((rel, exp))

    # SD image with the selected test dirs
    stage = os.path.join(work, "stage")
    shutil.rmtree(stage, ignore_errors=True)
    for d in dirs:
        if os.path.isdir(os.path.join(tests_dir, d)):
            shutil.copytree(os.path.join(tests_dir, d), os.path.join(stage, d))
    sd = os.path.join(work, "sd.img")
    subprocess.check_call([sys.executable, os.path.join(ROOT, "tools", "mkimage.py"), "--emu",
                           "-k", a.kernel, "-o", sd, "--size", "256M", "--no-music",
                           "--extra", f"{stage}=/t"], stdout=subprocess.DEVNULL)

    regex_tests = regex_output_tests(tests_dir)
    failed_dir = os.path.join(work, "failed")
    shutil.rmtree(failed_dir, ignore_errors=True)
    q = queue.Queue()
    for item in plan:
        q.put(item)
    lock = threading.Lock()
    done = [0]
    t0 = time.time()

    def worker(wid):
        r = Runner(a.kernel, sd, wid, art, a.timeout)
        try:
            while True:
                try:
                    rel, exp = q.get_nowait()
                except queue.Empty:
                    return
                try:
                    status, out = r.run(rel)
                except Exception as ex:      # guest trouble: restart and record
                    r.stop()
                    status, out = "crash", str(ex).encode()
                # CPython printed host paths (__file__, sys.argv[0]); the guest runs /sd/t/...
                exp = exp.replace(tests_dir.encode() + b"/", b"/sd/t/")
                if status == "ok" and rel in regex_tests:
                    out = apply_regex_exp(out, exp)
                if status == "ok" and out == b"SKIP\n":
                    res = {"result": "skip", "why": "test printed SKIP"}
                elif status == "ok" and out == exp:
                    res = {"result": "pass"}
                else:
                    res = {"result": "fail", "status": status}
                    os.makedirs(failed_dir, exist_ok=True)
                    base = os.path.join(failed_dir, rel.replace("/", "__"))
                    with open(base + ".out", "wb") as f:
                        f.write(out)
                    with open(base + ".exp", "wb") as f:
                        f.write(exp)
                with lock:
                    results[rel] = res
                    done[0] += 1
                    mark = {"pass": ".", "skip": "s", "fail": "F"}[res["result"]]
                    OUT.write(mark if res["result"] != "fail" else f"\nFAIL {rel} ({status})\n")
                    OUT.flush()
        finally:
            r.stop()

    threads = [threading.Thread(target=worker, args=(i,)) for i in range(max(1, min(a.jobs, len(plan))))]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    print()

    # classify against expectations
    new_fail, xfail, fixed = [], [], []
    for rel, res in sorted(results.items()):
        e = expectations.get(rel)
        if res["result"] == "fail":
            if e and e[0] == "xfail":
                res["result"] = "xfail"
                res["why"] = e[1]
                xfail.append(rel)
            else:
                new_fail.append(rel)
        elif res["result"] == "pass" and e and e[0] == "xfail":
            fixed.append(rel)
    counts = {}
    for res in results.values():
        counts[res["result"]] = counts.get(res["result"], 0) + 1
    summary = {"version": version, "kernel": a.kernel, "seconds": round(time.time() - t0, 1),
               "counts": counts, "new_failures": new_fail, "known_failures": xfail,
               "now_passing": fixed, "tests": results}
    with open(os.path.join(work, "results.json"), "w") as f:
        json.dump(summary, f, indent=1, sort_keys=True)
    print(f"MicroPython {version} test suite on CardputerOS: "
          + ", ".join(f"{k} {v}" for k, v in sorted(counts.items())) + f" ({summary['seconds']} s)")
    for rel in new_fail:
        base = os.path.join(failed_dir, rel.replace("/", "__"))
        print(f"  NEW FAILURE {rel}  (diff: {base}.out vs .exp)")
        try:
            with open(base + ".exp", "rb") as f1, open(base + ".out", "rb") as f2:
                exp_l = f1.read().decode("utf-8", "replace").splitlines()
                out_l = f2.read().decode("utf-8", "replace").splitlines()
            for line in list(difflib.unified_diff(exp_l, out_l, "expected", "cardputer", lineterm="", n=1))[:12]:
                print("      " + line)
        except OSError:
            pass
    for rel in fixed:
        print(f"  now passing (remove from expectations.txt): {rel}")
    print(f"results: {os.path.relpath(os.path.join(work, 'results.json'), ROOT)}")
    return 1 if new_fail else 0


if __name__ == "__main__":
    sys.exit(main())
