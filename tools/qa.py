#!/usr/bin/env python3
"""QA round: build everything, run host + integration tests, regenerate docs/STATUS.md.

  python3 tools/qa.py                 # full round (strict link check, build, host tests, integration)
  python3 tools/qa.py --quick         # skip slow integration tests
  python3 tools/qa.py --no-tests      # only build + status table

STATUS.md is regenerated from scratch except for the block between
<!-- notes --> and <!-- /notes -->, which is kept (hand-written notes).
Raw outputs go to build/qa/ (build.log, strict.log, hosttests/*.log).
"""
import argparse
import json
import os
import re
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QA = os.path.join(ROOT, "build", "qa")

# path prefix -> owning agent (docs/AGENTS.md); first match wins
OWNERS = [
    ("drivers/pv/pv_udc.c", "usb"), ("drivers/usb", "usb"), ("services/usb", "usb"),
    ("services/update", "update"), ("apps/usb", "update"), ("services/diag", "image"),
    ("drivers/pv", "kernel"), ("kernel", "kernel"), ("lib/libc", "libc"), ("drivers/soc", "soc"),
    ("drivers/display", "display"), ("drivers/input", "input"), ("drivers/storage", "storage"),
    ("fs", "storage"), ("drivers/audio", "audio"), ("lib/codecs", "music"), ("services/player", "music"),
    ("apps/music", "music"), ("net/core", "net"), ("drivers/wifi", "wifi"), ("drivers/bt", "bt"),
    ("lib/crypto", "crypto"), ("net/ssh", "ssh"), ("gui/term", "term"), ("apps/terminal", "term"),
    ("apps/sshclient", "term"), ("services/shell", "shell"), ("gui/gfx", "gui"), ("gui/ui", "gui"),
    ("apps/launcher", "apps"), ("apps/settings", "apps"), ("apps/files", "apps"), ("apps/about", "apps"),
    ("drivers/board", "power"), ("services/power", "power"), ("emu", "emu"),
    ("lib/python", "python"), ("apps/python", "python"), ("services/elf", "elf"), ("sdk", "elf"),
    ("tools/mksdk.py", "elf"), ("tools/mkelfapp.py", "elf"),
]
AGENTS = ["kernel", "libc", "soc", "display", "input", "storage", "audio", "music", "net", "wifi", "bt",
          "crypto", "ssh", "term", "shell", "gui", "apps", "power", "emu", "image", "usb", "update", "python", "elf"]
# integration test areas each agent is (mostly) responsible for
AGENT_TESTS = {
    "kernel": ["boot."], "libc": ["boot.selftest"], "storage": ["sd.", "settings."], "shell": ["shell."],
    "gui": ["ui.launcher"], "apps": ["ui.apps"], "music": ["audio."], "audio": ["audio.wav"],
    "net": ["net."], "ssh": ["ssh."], "wifi": ["wifi."], "bt": ["bt."], "power": ["power."],
    "emu": ["net.dhcp"], "display": ["ui.launcher"], "input": ["ui.launcher"],
    "usb": ["usb."], "update": ["update."], "python": ["python."], "elf": ["elf."],
}


def owner_of(rel):
    if rel.startswith("third_party/"):
        return "third_party"
    for pre, who in OWNERS:
        if rel == pre or rel.startswith(pre + "/"):
            return who
    return "?"


def sh(cmd, log=None, timeout=None, env=None):
    t0 = time.time()
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=ROOT, timeout=timeout,
                       env=env)
    if log:
        os.makedirs(os.path.dirname(log), exist_ok=True)
        with open(log, "w") as f:
            f.write(r.stdout)
    return r.returncode, r.stdout, time.time() - t0


def module_list():
    _, out, _ = sh([sys.executable, "tools/build.py", "--list", "-B", "build/image"])
    mods = []
    for ln in out.splitlines():
        p = ln.split()
        if len(p) >= 2 and p[1].isdigit():
            mods.append((p[0], int(p[1])))
    return mods


def parse_build(out):
    failed = {}
    for m in re.finditer(r"==== MODULE FAILED: (\S+) ====\n(.*?)(?=\n==== MODULE FAILED|\nFAILED MODULES:|\Z)", out, re.S):
        errs = [ln.strip() for ln in m.group(2).splitlines() if re.search(r"error|undefined", ln)]
        failed[m.group(1)] = errs[:3] or m.group(2).strip().splitlines()[:2]
    warnings = {}
    for ln in out.splitlines():
        m = re.match(r"([\w/.\-]+\.[cS]):\d+:\d+: warning:", ln)
        if m:
            rel = m.group(1)
            warnings.setdefault(rel, 0)
            warnings[rel] += 1
    m = re.search(r"UNRESOLVED SYMBOLS[^:]*: (.*)", out)
    unresolved = m.group(1).split() if m else []
    ok = re.search(r"^OK (\S+) \((\d+) bytes\)", out, re.M)
    return dict(failed=failed, warnings=warnings, unresolved=unresolved, linked=bool(ok),
                size=int(ok.group(2)) if ok else 0)


def symbol_owner_guess(sym):
    pre = [("cz_gfx", "gui"), ("cz_font", "gui"), ("cz_ui", "gui"), ("cz_theme", "gui"), ("cz_app", "gui"),
           ("cz_gpio", "soc"), ("cz_i2c", "soc"), ("cz_spi", "soc"), ("cz_dma", "soc"), ("cz_mbox", "soc"),
           ("cz_uart", "soc"), ("cz_rng", "soc"), ("cz_wdt", "soc"), ("cz_clk", "soc"),
           ("cz_net", "net"), ("cz_tcp", "net"), ("cz_udp", "net"), ("cz_dns", "net"), ("cz_ip", "net"),
           ("cz_sock", "net"), ("cz_ping", "net"), ("cz_sntp", "net"),
           ("cz_wifi", "wifi"), ("cz_bt", "bt"), ("cz_hci", "bt"), ("cz_ssh", "ssh"), ("cz_term", "term"),
           ("cz_tty", "shell"), ("cz_shell", "shell"), ("cz_serial", "shell"),
           ("cz_setting", "storage"), ("cz_open", "storage"), ("cz_read", "storage"), ("cz_write", "storage"),
           ("cz_close", "storage"), ("cz_stat", "storage"), ("cz_seek", "storage"), ("cz_tell", "storage"),
           ("cz_fsize", "storage"), ("cz_fsync", "storage"), ("cz_unlink", "storage"), ("cz_rename", "storage"),
           ("cz_mkdir", "storage"), ("cz_opendir", "storage"), ("cz_closedir", "storage"),
           ("cz_is_mounted", "storage"), ("cz_mount", "storage"), ("cz_dir", "storage"),
           ("cz_sd", "storage"), ("cz_blk", "storage"), ("cz_fs", "storage"), ("cz_path", "storage"),
           ("cz_player", "music"), ("cz_decoder", "music"), ("cz_audio", "audio"), ("cz_pm", "power"),
           ("cz_battery", "power"), ("cz_ioe", "power"), ("cz_rtc", "power"), ("cz_board", "power"),
           ("cz_crypto", "crypto"), ("cz_sha", "crypto"), ("cz_x25519", "crypto"), ("cz_ed25519", "crypto"),
           ("cz_chacha", "crypto"), ("cz_aes", "crypto"), ("cz_random", "crypto"), ("cz_base64", "crypto"),
           ("cz_hmac", "crypto"), ("cz_display", "display"), ("cz_lcd", "display"), ("cz_backlight", "display"),
           ("cz_key", "input"), ("cz_input", "input")]
    for p, who in pre:
        if sym.startswith(p):
            return who
    if not sym.startswith("cz_"):
        return "libc"
    return "?"


def host_tests():
    res = {}
    base = os.path.join(ROOT, "tests", "host")
    if not os.path.isdir(base):
        return res
    dirs = [d for d in sorted(os.listdir(base)) if os.path.isfile(os.path.join(base, d, "run.sh"))]

    def one(d):
        try:
            # emulator-based suites take KERNEL=...: test the integrated kernel
            env = dict(os.environ, KERNEL=os.path.join(ROOT, "build", "image", "kernel8.img"))
            rc, out, dt = sh(["sh", os.path.join(base, d, "run.sh")], log=os.path.join(QA, "hosttests", d + ".log"),
                             timeout=600, env=env)
        except subprocess.TimeoutExpired:
            rc, out, dt = 124, "timeout", 600
        last = [ln for ln in out.replace(ROOT + os.sep, "").strip().splitlines() if ln.strip()][-1:] or [""]
        return dict(rc=rc, last=last[0][:120], seconds=round(dt, 1))

    with ThreadPoolExecutor(max(1, min(6, (os.cpu_count() or 2) // 3))) as ex:
        for d, r in zip(dirs, ex.map(one, dirs)):
            res[d] = r
    return res


def agent_doc(agent):
    return os.path.exists(os.path.join(ROOT, "docs", "modules", agent + ".md"))


def render(mods, build, strict_rc, hosts, integ, prev_notes):
    now = time.strftime("%Y-%m-%d %H:%M")
    L = []
    L.append("# CardputerOS status\n")
    L.append(f"Generated by `python3 tools/qa.py` on {now} (build dir `build/image`). "
             "Legend: ✅ ok · ❌ broken · ⏳ not landed yet / skipped · ⚠️ warnings.\n")
    L.append("## Summary\n")
    nfail = len(build["failed"])
    L.append(f"* Modules: **{len(mods)}** discovered, **{len(mods) - nfail}** compile, "
             f"**{nfail}** failing{': ' + ', '.join(sorted(build['failed'])) if nfail else ''}.")
    L.append(f"* Link: {'✅ kernel8.img ' + str(build['size'] // 1024) + ' KiB' if build['linked'] else '❌ link failed'}; "
             f"strict build (`--strict`): {'✅ clean' if strict_rc == 0 else '❌ fails'}; "
             f"unresolved symbols: **{len(build['unresolved'])}**.")
    if integ:
        c = integ["counts"]
        L.append(f"* Integration tests: ✅ {c['PASS']} pass · ❌ {c['FAIL'] + c['ERROR']} fail · ⏳ {c['SKIP']} skip "
                 f"(details: `build/test-artifacts/results.md`).")
    if hosts:
        ok = sum(1 for h in hosts.values() if h["rc"] == 0)
        L.append(f"* Host unit tests: {ok}/{len(hosts)} suites pass.")
    L.append("")

    # per agent
    L.append("## Per agent / module\n")
    L.append("| agent | modules (files) | builds | host tests | integration | docs | notes |")
    L.append("|---|---|---|---|---|---|---|")
    by_agent = {}
    for rel, n in mods:
        by_agent.setdefault(owner_of(rel), []).append((rel, n))
    integ_res = {r["test"]: r for r in (integ["results"] if integ else [])}
    for agent in AGENTS + ["third_party"]:
        ms = by_agent.get(agent, [])
        if agent in ("image",):
            continue
        mtxt = ", ".join(f"`{r}` ({n})" for r, n in ms) or "—"
        if not ms and agent not in ("emu",):
            bstate = "⏳"
        elif any(r in build["failed"] for r, _ in ms):
            bstate = "❌ " + ", ".join(r for r, _ in ms if r in build["failed"])
        elif ms:
            w = sum(v for k, v in build["warnings"].items() if any(k.startswith(r + "/") for r, _ in ms))
            bstate = "✅" + (f" ⚠️{w}w" if w else "")
        else:
            bstate = "n/a"
        ht = hosts.get(agent)
        htxt = ("✅" if ht["rc"] == 0 else "❌") if ht else "—"
        tests = []
        for pre in AGENT_TESTS.get(agent, []):
            for name, r in integ_res.items():
                if name.startswith(pre):
                    sym = {"PASS": "✅", "FAIL": "❌", "ERROR": "❌", "SKIP": "⏳"}[r["status"]]
                    tests.append(f"{sym}{name}")
        unresolved = [s for s in build["unresolved"] if symbol_owner_guess(s) == agent]
        notes = []
        if unresolved:
            notes.append(f"missing: {' '.join(unresolved[:8])}{' …' if len(unresolved) > 8 else ''}")
        if agent in build.get("failed_err", {}):
            notes.append(build["failed_err"][agent])
        L.append(f"| {agent} | {mtxt} | {bstate} | {htxt} | {' '.join(sorted(set(tests))) or '—'} | "
                 f"{'✅' if agent_doc(agent) else '—'} | {'; '.join(notes).replace('|', '/')} |")
    L.append("")

    if build["failed"]:
        L.append("## Build failures\n")
        for rel, errs in sorted(build["failed"].items()):
            L.append(f"* `{rel}` ({owner_of(rel)}):")
            for e in errs:
                L.append(f"  `{e[:200]}`")
        L.append("")
    if build["unresolved"]:
        L.append("## Unresolved symbols (by probable owner)\n")
        grp = {}
        for s in build["unresolved"]:
            grp.setdefault(symbol_owner_guess(s), []).append(s)
        for who, syms in sorted(grp.items()):
            L.append(f"* **{who}**: {' '.join(sorted(syms))}")
        L.append("")
    if integ:
        L.append("## Integration tests\n")
        L.append("| test | result | detail |\n|---|---|---|")
        for r in integ["results"]:
            d = r["detail"].replace("|", "/").replace("\n", " ")
            L.append(f"| {r['test']} | {r['status']} | {d[:220]} |")
        L.append("")
    if hosts:
        L.append("## Host unit tests (`tests/host/*/run.sh`)\n")
        L.append("| suite | result | last line |\n|---|---|---|")
        for k, h in hosts.items():
            L.append(f"| {k} | {'PASS' if h['rc'] == 0 else 'FAIL (rc %d)' % h['rc']} | {h['last'].replace('|', '/')} |")
        L.append("")
    L.append("## Notes\n")
    L.append("<!-- notes -->")
    L.append(prev_notes.strip() if prev_notes.strip() else "(none)")
    L.append("<!-- /notes -->\n")
    return "\n".join(L)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("--no-tests", action="store_true")
    ap.add_argument("--no-strict", action="store_true")
    ap.add_argument("--status", default=os.path.join(ROOT, "docs", "STATUS.md"))
    args = ap.parse_args()
    os.makedirs(QA, exist_ok=True)

    strict_rc = None
    if not args.no_strict:
        # separate dir: a failed strict link must not delete build/image/kernel8.elf
        strict_rc, out, dt = sh([sys.executable, "tools/build.py", "-B", "build/image-strict", "-j4", "--strict"],
                                log=os.path.join(QA, "strict.log"))
        print(f"strict build: rc={strict_rc} ({dt:.0f}s)")
    rc, out, dt = sh([sys.executable, "tools/build.py", "-B", "build/image", "-j4"], log=os.path.join(QA, "build.log"))
    build = parse_build(out)
    print(f"build: linked={build['linked']} failed={list(build['failed'])} unresolved={len(build['unresolved'])} ({dt:.0f}s)")
    mods = module_list()
    hosts, integ = {}, None
    if not args.no_tests:
        hosts = host_tests()
        print("host tests: " + ", ".join(f"{k}={'ok' if v['rc'] == 0 else 'FAIL'}" for k, v in hosts.items()))
        cmd = [sys.executable, "tests/integration/run_all.py", "-B", "build/image", "--build"] + (["--quick"] if args.quick else [])
        rc, out, dt = sh(cmd, log=os.path.join(QA, "integration.log"))
        print(out[out.rfind("\n", 0, out.rfind("PASS ")) + 1:].strip() if "PASS " in out else out[-500:])
        try:
            with open(os.path.join(ROOT, "build", "test-artifacts", "results.json")) as f:
                integ = json.load(f)
        except OSError:
            integ = None
    prev = ""
    if os.path.exists(args.status):
        txt = open(args.status).read()
        m = re.search(r"<!-- notes -->\n(.*?)<!-- /notes -->", txt, re.S)
        if m and m.group(1).strip() != "(none)":
            prev = m.group(1)
    with open(args.status, "w") as f:
        f.write(render(mods, build, strict_rc if strict_rc is not None else (1 if build["unresolved"] else 0),
                       hosts, integ, prev))
    print(f"wrote {os.path.relpath(args.status, ROOT)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
