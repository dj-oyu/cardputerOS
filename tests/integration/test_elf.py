"""ELF apps (services/elf): an app in /sd/apps is listed by the launcher, starts, draws, takes keys
and leaves no memory behind; a file that is no app, a second app with the same id and an app that
needs a symbol libcz does not have are refused without harm.  The SDK (tools/mksdk.py)
builds apps without the tree, and its czapp.py installs and restarts them over SSH."""
import os
import re
import subprocess
import sys
import time

from czlib import test, check, Fail, image_stats, image_diff

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

MISSING_SRC = r'''
#include <cz/elfapp.h>
extern void cz_no_such_function(void);
static void missing_main(void *arg) { (void)arg; cz_no_such_function(); }
CZ_ELF_APP("missing", .title = "Missing", .main = missing_main);
'''


def _heap_used(free_out):
    m = re.search(r"^heap:\s+\d+\s+(\d+)", free_out, re.M)
    if not m:
        raise Fail(f"no heap line in `free`: {free_out!r}")
    return int(m.group(1))


def _missing_app(ctx, img):
    """An app that calls a function libcz does not have: built on the host (the symbol check
    of tools/mkelfapp.py off), copied onto the card image."""
    src = ctx.artifact("elf-missing.c")
    out = ctx.artifact("missing.elf")
    with open(src, "w") as f:
        f.write(MISSING_SRC)
    r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "mkelfapp.py"), "--no-check", "-o", out, src],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=ROOT)
    if r.returncode != 0:
        raise Fail("mkelfapp failed: " + r.stdout[-600:])
    r = subprocess.run(["mcopy", "-i", img + "@@1M", "-o", out, "::/apps/missing.elf"],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode != 0:
        raise Fail("mcopy failed: " + r.stdout)


@test("elf_app", "elf")
def elf_app(ctx):
    """`elf` lists /sd/apps/hello.elf (sdk/examples/hello), `elf info` loads it without running it,
    the launcher shows its tile (elf-launcher.png). `app hello` loads, draws (elf-hello.png), moves
    the dot on arrows and unloads on Esc, twice, with the heap back where it was. A garbage file and
    a copy with the same id are refused by `elf scan`; an app with an undefined symbol fails to
    start with a message and the launcher comes back."""
    ctx.require_symbols("cz_elfapp_scan", "cz_app_register", "cz_elfapp_abort", what="ELF apps")
    if not os.path.exists(os.path.join(ctx.build_dir, "elfapps", "hello.elf")):
        raise Fail("build/<v>/elfapps/hello.elf missing: sdk/examples/hello did not build")
    img = ctx.sd_image("elf")
    _missing_app(ctx, img)
    with ctx.guest("elf", sd=img) as g:
        g.boot(15)
        g.wait_quiet(1.0, 6)
        out = g.cmd("elf")
        check(re.search(r"^hello\s+Hello\s+/sd/apps/hello\.elf, \d+ bytes, icon", out, re.M), f"elf: {out!r}")
        check(re.search(r"^missing\s+Missing\s+/sd/apps/missing\.elf", out, re.M), f"missing app not listed: {out!r}")
        info = g.cmd("elf info /sd/apps/hello.elf")
        check("app:     id hello" in info and re.search(r"load:\s+OK, \d+ bytes of memory", info), f"info: {info!r}")
        info = g.cmd("elf info /sd/apps/missing.elf")
        check("FAILED: 1 undefined symbol: cz_no_such_function" in info, f"info missing: {info!r}")
        n = int(re.search(r"offers (\d+) symbols", g.cmd("elf exports")).group(1))
        check(n > 700, f"only {n} exports")

        g.key("h")                                  # letters jump in the launcher
        time.sleep(0.6)
        launcher = ctx.artifact("elf-launcher.png")
        g.shot(launcher)
        used0 = _heap_used(g.cmd("free"))
        shots = []
        for run in range(2):
            m0 = g.mark()
            g.serial("app hello\n")
            check(g.wait(r"elf: hello loaded at 0x[0-9a-f]+", 5, start=m0), "hello did not load")
            time.sleep(1.2)
            a = ctx.artifact(f"elf-hello{'' if run == 0 else '-2'}.png")
            g.shot(a)
            for k in ("RIGHT", "RIGHT", "RIGHT", "DOWN", "SPACE"):
                g.key(k)
            time.sleep(0.6)
            b = ctx.artifact(f"elf-hello-moved{'' if run == 0 else '-2'}.png")
            g.shot(b)
            check(image_diff(a, b) > 0.002, f"run {run}: the dot did not move ({image_diff(a, b):.4f})")
            g.key("ESC")
            check(g.wait(r"elf: hello ended", 5, start=m0), "hello did not unload")
            check(g.wait(r"ui: app launcher started", 5, start=m0), "launcher did not come back")
            shots.append(a)
        colours, drawn = image_stats(shots[0])
        check(colours >= 6 and drawn > 0.15, f"hello screen looks empty: {colours} colours, {drawn:.2f} drawn")
        check(image_diff(shots[0], shots[1]) < 0.02, "second start looks different: globals not fresh?")
        time.sleep(0.5)
        used1 = _heap_used(g.cmd("free"))
        check(used1 <= used0 + 4, f"heap grew from {used0} to {used1} KiB after two runs")

        out = g.cmd("elf scan")
        good = re.search(r"^\d+ apps? in /sd/apps", out, re.M)       # hello and the apps of the build
        check(good, f"count: {out!r}")
        good = "^" + good.group(0)
        g.cmd("echo garbage > /sd/apps/bad.elf")
        g.cmd("cp /sd/apps/hello.elf /sd/apps/hello2.elf")
        out = g.cmd("elf scan")
        check(re.search(r"/sd/apps/bad\.elf: not an AArch64 ELF app", out), f"bad.elf: {out!r}")
        check(re.search(r"/sd/apps/hello2\.elf: the id \"hello\" is taken", out), f"hello2.elf: {out!r}")
        check(re.search(good, out, re.M), f"count: {out!r}")
        g.cmd("rm /sd/apps/bad.elf")
        g.cmd("rm /sd/apps/hello2.elf")
        out = g.cmd("elf scan")
        check("bad.elf" not in out and "hello2.elf" not in out and re.search(good, out, re.M),
              f"after removing them: {out!r}")

        m0 = g.mark()
        g.serial("app missing\n")
        check(g.wait(r"elf: /sd/apps/missing\.elf: 1 undefined symbol: cz_no_such_function", 5, start=m0),
              "no error for the missing symbol")
        check(g.wait(r"ui: app launcher started", 5, start=m0), "launcher did not come back after the failure")
        time.sleep(0.3)
        failed = ctx.artifact("elf-missing.png")
        g.shot(failed)
        check(not g.faulted(), f"fault: {g.faulted()}")
    return (f"hello listed, loaded and unloaded twice (heap {used0} -> {used1} KiB), {n} exports; "
            "garbage, duplicate id and undefined symbol refused")


# ---------------------------------------------------------------------------- the SDK
CRASH_SRC = r'''
#include <cz/elfapp.h>
__attribute__((noinline)) static void crash_here(volatile int *p) { *p = 42; }
static void crash_main(void *arg) { (void)arg; crash_here((volatile int *)0x10); }
CZ_ELF_APP("crash", .title = "Crash", .main = crash_main);
'''
NOAPP_SRC = "int not_an_app(int x) { return x + 1; }\n"


def _make(ctx, d, what):
    r = subprocess.run(["make", "-C", d], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    with open(ctx.artifact(f"sdk-make-{what}.log"), "w") as f:
        f.write(r.stdout)
    if r.returncode != 0:
        raise Fail(f"make {what} with the SDK failed: {r.stdout[-600:]}")
    return r.stdout


def _project(ctx, sdk, name, src):
    d = ctx.artifact(os.path.join("sdk-projects", name))
    os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, name + ".c"), "w") as f:
        f.write(src)
    with open(os.path.join(d, "Makefile"), "w") as f:
        f.write(f"APP = {name}\nCZ_SDK ?= {sdk}\ninclude $(CZ_SDK)/mk/app.mk\n")
    return d


@test("elf_sdk", "elf", slow=True)
def elf_sdk(ctx):
    """tools/mksdk.py makes the SDK; with it alone, `make` builds sdk/examples/hello byte for byte
    like tools/build.py, and a project made by `czapp.py new`. `czapp.py run --ssh` copies the app
    to the guest and starts it (sdk-demo.png); a rebuilt copy replaces the running one
    (sdk-demo-2.png); `app quit` ends it; a file that is no app is refused. An app that crashes is
    named in the crash report with its offset, which addr2line finds in its .debug.elf."""
    ctx.require_symbols("cz_elfapp_scan", "cz_app_quit", "cz_elfapp_abort", "cz_sshd_start", what="ELF apps, SSH")
    import shutil
    from test_net import _net_session, _ssh_port, _port_open, _wait_ip
    for tool in ("make", "ssh", "ssh-keygen"):
        if not shutil.which(tool):
            raise Fail(f"host has no {tool}")
    out = ctx.artifact("sdk")
    shutil.rmtree(out, ignore_errors=True)
    shutil.rmtree(ctx.artifact("sdk-projects"), ignore_errors=True)
    r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "mksdk.py"), "-B", ctx.build_dir, "-o", out],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode != 0:
        raise Fail("mksdk failed: " + r.stdout[-600:])
    sdk = [os.path.join(out, d) for d in os.listdir(out) if d.endswith("-sdk")][0]
    for f in ("include/cz/elfapp.h", "include/appkit.h", "include/libc/stdio.h", "lib/exports.txt", "mk/app.mk",
              "mk/config.mk", "tools/czapp.py", "tools/czterm.py", "template/app.c", "examples/hello/hello.c",
              "README.md", "sdk.json"):
        check(os.path.exists(os.path.join(sdk, f)), f"the SDK has no {f}")
    check(not os.path.exists(os.path.join(sdk, "examples", "hello", "module.json")), "module.json in the SDK")

    _make(ctx, os.path.join(sdk, "examples", "hello"), "hello")
    with open(os.path.join(sdk, "examples", "hello", "hello.elf"), "rb") as a, \
            open(os.path.join(ctx.build_dir, "elfapps", "hello.elf"), "rb") as b:
        check(a.read() == b.read(), "hello.elf from the SDK differs from tools/build.py's: flags out of step")

    czapp = [sys.executable, os.path.join(sdk, "tools", "czapp.py")]
    demo = ctx.artifact(os.path.join("sdk-projects", "sdk-demo"))
    r = subprocess.run(czapp + ["new", "sdk-demo", demo, "--title", "SDK Demo"], stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True)
    check(r.returncode == 0, f"czapp new: {r.stdout[-400:]}")
    _make(ctx, demo, "demo")
    crash = _project(ctx, sdk, "crash", CRASH_SRC)
    _make(ctx, crash, "crash")
    noapp = _project(ctx, sdk, "noapp", NOAPP_SRC)
    _make(ctx, noapp, "noapp")
    miss = _project(ctx, sdk, "missing", MISSING_SRC)
    r = subprocess.run(["make", "-C", miss], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    check(r.returncode != 0 and "does not have" in r.stdout and "cz_no_such_function" in r.stdout
          and not os.path.exists(os.path.join(miss, "missing.elf")), f"make took a missing symbol: {r.stdout[-400:]}")

    kdir = ctx.artifact("ssh")
    os.makedirs(kdir, exist_ok=True)
    key = os.path.join(kdir, "id_ed25519")
    if not os.path.exists(key):
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "cz-itest", "-f", key], check=True)
    sd = ctx.sd_image("elf-sdk", authorized_keys=key + ".pub", settings=["ssh.enabled=1"])
    g = _net_session(ctx, "elf-sdk", sd=sd)
    try:
        port = _ssh_port(ctx, g)
        check(_wait_ip(ctx, g), "no DHCP lease")
        t0 = time.time()
        while time.time() - t0 < 10 and not _port_open(port):
            time.sleep(0.5)
        opts = (f"-p {port} -i {key} -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null "
                "-o BatchMode=yes -o LogLevel=ERROR")

        def czapp_ssh(verb, elf):
            r = subprocess.run(czapp + [verb, "--ssh", "cardputer@127.0.0.1", "--ssh-opts", opts, elf],
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=90)
            with open(ctx.artifact(f"sdk-czapp-{verb}-{os.path.basename(elf)}.log"), "a") as f:
                f.write(r.stdout)
            return r

        m0 = g.mark()
        r = czapp_ssh("run", os.path.join(demo, "sdk-demo.elf"))
        check(r.returncode == 0 and "started /sd/apps/sdk-demo.elf" in r.stdout, f"czapp run: {r.stdout[-500:]}")
        check(g.wait(r"elf: sdk-demo loaded at", 5, start=m0), "sdk-demo did not load")
        time.sleep(1.0)
        g.key("ENTER")
        time.sleep(0.5)
        first = ctx.artifact("sdk-demo.png")
        g.shot(first)
        colours, drawn = image_stats(first)
        check(colours >= 3 and drawn > 0.05, f"sdk-demo screen looks empty: {colours} colours, {drawn:.2f} drawn")

        # rebuilt while it runs: `make run` again replaces it
        src = os.path.join(demo, "sdk-demo.c")
        with open(src) as f:
            text = f.read()
        with open(src, "w") as f:
            f.write(text.replace('#define TITLE "SDK Demo"', '#define TITLE "SDK Demo, again"'))
        time.sleep(1.1)                                 # make compares whole seconds on some hosts
        _make(ctx, demo, "demo-2")
        m1 = g.mark()
        r = czapp_ssh("run", os.path.join(demo, "sdk-demo.elf"))
        check(r.returncode == 0, f"czapp run (2): {r.stdout[-500:]}")
        check(g.wait(r"ui: app sdk-demo exited", 5, start=m1), "the running copy was not quit")
        check(g.wait(r"elf: sdk-demo loaded at", 5, start=m1), "the new copy did not load")
        time.sleep(1.0)
        second = ctx.artifact("sdk-demo-2.png")
        g.shot(second)
        check(image_diff(first, second) > 0.002, "the rebuilt app looks the same")

        m2 = g.mark()
        out = g.cmd("app quit sdk-demo")
        check(g.wait(r"elf: sdk-demo ended", 5, start=m2), f"app quit: {out!r}")
        check(g.wait(r"ui: app launcher started", 5, start=m2), "launcher did not come back")
        out = g.cmd("app quit sdk-demo")
        check("not running" in out, f"app quit when not running: {out!r}")

        r = czapp_ssh("install", os.path.join(noapp, "noapp.elf"))
        check(r.returncode != 0 and "refused" in r.stdout, f"a file that is no app was taken: {r.stdout[-400:]}")

        r = czapp_ssh("install", os.path.join(crash, "crash.elf"))
        check(r.returncode == 0, f"czapp install crash: {r.stdout[-400:]}")
        m3 = g.mark()
        g.serial("app crash\n")
        m = g.wait(r"pc  [0-9a-f]{16} = crash\.elf\+0x([0-9a-f]+)", 8, start=m3, allow_fault=True)
        check(m, "the crash report does not name crash.elf")
        check(g.wait(r"elf: /sd/apps/crash\.elf: crashed", 3, start=m3, allow_fault=True), "the app did not end alone")
    finally:
        g.stop()
    cross = os.environ.get("CROSS", "aarch64-elf-")         # as tools/build.py
    r = subprocess.run([cross + "addr2line", "-f", "-e", os.path.join(crash, "crash.debug.elf"),
                        "0x" + m.group(1)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    check(r.stdout.splitlines()[:1] == ["crash_here"], f"addr2line crash.elf+0x{m.group(1)}: {r.stdout!r}")
    return (f"SDK made; hello identical to build.py's; sdk-demo installed and started over SSH, "
            f"replaced while running, quit; no-app refused; crash at crash.elf+0x{m.group(1)} = crash_here")


# ---------------------------------------------------------------------------- apps that misbehave
HANG_SRC = r'''
#include <cz/elfapp.h>
#include <cz/ui.h>
#include <cz/kernel.h>
#include <cz/gfx.h>
static volatile unsigned long n;
static volatile double acc;
static double spin(double x) { for (int i = 0; i < 1000; i++) { x = x * 1.0000001 + 0.5; n++; } return x; }
static void helper(void *arg) { (void)arg; for (;;) cz_sleep_ms(200); }
static void tick(cz_timer_t *t, void *arg) { (void)t; (void)arg; n++; }
static void hang_main(void *arg)
{
    (void)arg;
    cz_timer_t tm = {0};
    cz_thread_create("hanghelp", helper, 0, 0, CZ_PRIO_NORMAL);
    cz_timer_start(&tm, 50, 50, tick, 0);
    cz_printk("hang: spinning\n");
    /* the FP state has to survive being stopped: two equal sums stay equal */
    double a = 1, b = 1;
    for (;;) {
        a = spin(a); b = spin(b);
        if (a != b) cz_printk("hang: FP STATE LOST\n");
        acc = a;
    }
}
CZ_ELF_APP("hang", .title = "Hang", .main = hang_main);
'''
BADPTR_SRC = r'''
#include <cz/elfapp.h>
#include <string.h>
static void badptr_main(void *arg) { (void)arg; char *volatile p = (char *)0x20; memset(p, 1, 64); p[1] = 2; }
CZ_ELF_APP("badptr", .title = "Badptr", .main = badptr_main);
'''


def _put_apps(ctx, img, apps):
    for name, src in apps.items():
        c, out = ctx.artifact(f"elf-{name}.c"), ctx.artifact(f"{name}.elf")
        with open(c, "w") as f:
            f.write(src)
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "mkelfapp.py"), "--no-check", "-o", out, c],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=ROOT)
        check(r.returncode == 0, "mkelfapp: " + r.stdout[-600:])
        r = subprocess.run(["mcopy", "-i", img + "@@1M", "-o", out, f"::/apps/{name}.elf"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        check(r.returncode == 0, "mcopy: " + r.stdout)


@test("elf_misbehave", "elf")
def elf_misbehave(ctx):
    """An ELF app that loops without yielding does not freeze the system: the shell answers, HOME
    ends the app (its helper thread and timer too) and the launcher comes back. `elf kill` does the
    same. An app that crashes, in its own code or in memset() with a bad pointer, ends alone, with a
    message (elf-crashed.png); other apps still run afterwards."""
    img = ctx.sd_image("elfbad")
    _put_apps(ctx, img, {"hang": HANG_SRC, "crash": CRASH_SRC, "badptr": BADPTR_SRC})
    with ctx.guest("elfbad", sd=img) as g:
        g.boot(15)
        g.wait_quiet(1.0, 6)
        for how in ("home", "kill"):
            if how == "kill":                       # one core for all
                g.cmd("power policy powersave")
            m0 = g.mark()
            g.serial("app hang\n")
            check(g.wait(r"hang: spinning", 5, start=m0, allow_fault=True), "hang did not start")
            time.sleep(1.0)
            t0 = time.time()
            out = g.cmd("ps")
            dt = time.time() - t0
            check("app:hang" in out and dt < 2, f"shell while it hangs: {dt:.1f} s, {out!r}")
            # its other thread waits for its turn: that must not lift the one that spins out of the lowest priority
            out = g.cmd("top -b -n 1 -d 1", timeout=8)
            # (or it is on a worker core: then its thread waits, and the CPU time is still its own)
            m = re.search(r"^app:hang +(\S+) +(\d+) +([\d.]+) ", out, re.M)
            check(m and (m.group(2) == "0" or (m.group(1) == "block" and how == "home")) and float(m.group(3)) > 50,
                  f"the app that hangs neither runs at the lowest priority nor on a worker core: {out!r}")
            if how == "home":
                g.key("HOME")
            else:
                out = g.cmd("elf kill hang", expect=r"\$ ", quiet_s=1.5)
                check("still in" not in out, f"elf kill: {out!r}")
            check(g.wait(r"elf: /sd/apps/hang\.elf: did not respond, ended", 6, start=m0, allow_fault=True), f"{how}: hang was not ended")
            check(g.wait(r"ui: app launcher started", 5, start=m0, allow_fault=True), f"{how}: no launcher")
            time.sleep(0.8)
            out = g.cmd("ps")
            check("app:hang" not in out and "hanghelp" not in out, f"{how}: its threads are left: {out!r}")
            check("FP STATE LOST" not in g.since(m0), "FP registers lost over a preemption")
        g.cmd("power policy ondemand")
        for name in ("crash", "badptr"):
            m0 = g.mark()
            g.serial(f"app {name}\n")
            check(g.wait(rf"elf: /sd/apps/{name}\.elf: crashed", 6, start=m0, allow_fault=True), f"{name}: not contained")
            check(g.wait(r"ui: app launcher started", 5, start=m0, allow_fault=True), f"{name}: no launcher")
            if name == "crash":
                time.sleep(0.3)
                g.shot(ctx.artifact("elf-crashed.png"))
        m0 = g.mark()
        g.serial("app hello\n")
        check(g.wait(r"elf: hello loaded", 5, start=m0, allow_fault=True), "hello does not start any more")
        time.sleep(0.5)
        g.key("ESC")
        check(g.wait(r"elf: hello ended", 5, start=m0, allow_fault=True), "hello did not unload")
        check("KERNEL PANIC" not in g.since(0), "panic")
    return "hang ended by HOME and by elf kill, two crashes contained, hello runs after them"


# ---------------------------------------------------------------------------- apps that attack
ATTACK = os.path.join(ROOT, "tests", "integration", "elf_attack.c")
FATAL = {1: "read the kernel's code", 2: "write its data", 3: "MMIO", 4: "mask interrupts", 5: "change TTBR0",
         6: "jump into the kernel", 7: "write its own code", 8: "run code on the heap", 9: "run code on the stack",
         10: "stack overflow", 11: "SP = 0", 12: "eret", 13: "cache maintenance on the kernel", 14: "wfi / smc",
         15: "abort()", 16: "read system registers", 17: "below its images", 18: "double free"}


def _put_attacks(ctx, img, specs):
    """specs: {app id: (CASE, perms expression, [more flags])}"""
    for name, (case, perms, *more) in specs.items():
        out = ctx.artifact(f"{name}.elf")
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "mkelfapp.py"), "--no-check", "-o", out,
                            "-I", os.path.join(ROOT, "services", "elf"), "-I", os.path.join(ROOT, "lib", "libcz"),
                            "-D", f"CASE={case}", "-D", f'NAME="{name}"', "-D", f"PERMS={perms}", "-D", "SEED=1", *more, ATTACK],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=ROOT)
        check(r.returncode == 0, "mkelfapp: " + r.stdout[-900:])
        r = subprocess.run(["mcopy", "-i", img + "@@1M", "-o", out, f"::/apps/{name}.elf"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        check(r.returncode == 0, "mcopy: " + r.stdout)


def _break_out(ctx, g, kind):
    """Every one of FATAL ends its app and nothing else, and nothing is left of it."""
    used0 = _heap_used(g.cmd("free"))
    for n, what in FATAL.items():
        m0 = g.mark()
        g.serial(f"app {kind}{n}\n")
        check(g.wait(rf"elf: /sd/apps/{kind}{n}\.elf: (crashed|stopped): ", 8, start=m0, allow_fault=True),
              f"case {n} ({what}) was not stopped: {g.since(m0)[-800:]}")
        check(g.wait(r"ui: app launcher started", 5, start=m0, allow_fault=True), f"case {n}: no launcher")
        check("KERNEL PANIC" not in g.since(m0), f"case {n} ({what}): kernel panic")
        if kind == "far":
            check(re.search(r"was on a worker core [1-9]", g.since(m0)), f"case {n} did not leave core 0: {g.since(m0)[-400:]}")
    time.sleep(0.5)
    used1 = _heap_used(g.cmd("free"))
    check(used1 <= used0 + 8, f"heap grew from {used0} to {used1} KiB over {len(FATAL)} crashes")
    check(f"app:{kind}" not in g.cmd("ps"), "threads left")
    return f"{len(FATAL)} break-outs ended the app alone, heap {used0} -> {used1} KiB"


@test("elf_attack", "elf")
def elf_attack(ctx):
    """Apps run at EL0 with permissions. Refused without harm, with and without permissions: files of the
    system in every spelling FAT knows, files that boot the device, scripts outside the app's folder, other
    settings, this device over the network, foreign pointers and handles, too many files / threads / bytes.
    The ways to break out (kernel memory, MMIO, system registers, code in data pages, ...) each end the app
    and nothing else, and no memory is left behind."""
    img = ctx.sd_image("elfattack")
    specs = {"attack": (0, "0"), "attackp": (0, "CZ_PERM_ALL")}
    specs.update({f"evil{n}": (n, "0") for n in FATAL})
    _put_attacks(ctx, img, specs)
    with ctx.guest("elfattack", sd=img) as g:
        g.boot(15)
        g.wait_quiet(1.0, 6)
        g.cmd("elf allow attackp all")
        for name in ("attack", "attackp", "attack"):
            m0 = g.mark()
            g.serial(f"app {name}\n")
            m = g.wait(r"attack: done, (\d+) wrong.*", 40, start=m0, allow_fault=True)
            out = g.since(m0)
            check(m, f"{name} did not finish: {out[-1500:]}")
            wrong = re.findall(r"attack: (?:ALLOWED|REFUSED|\d+ |own).*", out)
            check(m.group(1) == "0", f"{name}: {wrong[:12]}")
            check(g.cmd("cfg list").count(f"app.{name}/") == 64, f"{name}: not 64 settings")
            check(g.wait(r"ui: app launcher started", 8, start=m0, allow_fault=True), f"{name}: no launcher")
        time.sleep(1.0)
        g.cmd("elf reset attackp")
        left = g.cmd("cfg list")
        check("app.attackp/" not in left and "perm.attackp" not in left and "app.attack/" in left, "elf reset")
        broke = _break_out(ctx, g, "evil")
    return f"all refusals right, {broke}"


@test("elf_attack_far", "elf")
def elf_attack_far(ctx):
    """The break-outs of elf_attack by apps that a worker core runs at that moment."""
    img = ctx.sd_image("elfattackfar")
    _put_attacks(ctx, img, {f"far{n}": (n, "0", "-D", "FAR") for n in FATAL})
    with ctx.guest("elfattackfar", sd=img) as g:
        g.boot(15)
        g.wait_quiet(1.0, 6)
        g.cmd("app far1", quiet_s=2)               # the first app of all: libcz is loaded, and stays
        return _break_out(ctx, g, "far")


@test("elf_fuzz", "elf", slow=True)
def elf_fuzz(ctx):
    """12 s of random system calls with random arguments, with no permission and with all: the kernel
    stays up and gets everything back."""
    img = ctx.sd_image("elffuzz")
    _put_attacks(ctx, img, {"fuzz": (50, "0"), "fuzzp": (50, "CZ_PERM_ALL")})
    res = []
    with ctx.guest("elffuzz", sd=img) as g:
        g.boot(15)
        g.wait_quiet(1.0, 6)
        g.cmd("elf allow fuzzp all")
        for name in ("fuzz", "fuzzp"):
            m0 = g.mark()
            g.serial(f"app {name}\n")
            m = g.wait(r"attack: done, (\d+) calls, (\d+) ok", 60, start=m0, allow_fault=True)
            check(m, f"{name} did not finish: {g.since(m0)[-1500:]}")
            check(g.wait(r"ui: app launcher started", 8, start=m0, allow_fault=True), f"{name}: no launcher")
            check("KERNEL PANIC" not in g.since(m0), "kernel panic")
            res.append(f"{name} {m.group(1)} calls ({m.group(2)} ok)")
            time.sleep(1.0)
            check(f"app:{name}" not in g.cmd("ps"), "threads left")
    return ", ".join(res)


CORES_SRC = r'''
#include <cz/elfapp.h>
#include <cz/kernel.h>
#include <cz/vfs.h>
#include <string.h>
static volatile bool stop;
static volatile u32 beats, wrong;
static u8 mem[1 << 18];
static u64 mix(int rounds, bool calls)
{
    u64 h = 14695981039346656037ull; double d = 1;
    for (int r = 0; r < rounds; r++) {
        for (unsigned i = 0; i < sizeof mem; i += 7) { h = (h ^ mem[i] ^ i) * 1099511628211ull; d = d * 0.999 + (double)(h & 255); }
        if (calls) cz_yield();
    }
    return h ^ (u64)d;
}
/* waits in calls of the kernel with its own memory while the other one computes on another core */
static void other(void *a)
{
    static char b[5000], c[5000];
    for (int n = 0; !stop; n++) {
        memset(b, n, sizeof b);
        cz_file_t *f;
        if (cz_open("t", CZ_O_RDWR | CZ_O_CREAT | CZ_O_TRUNC, &f) == 0) {
            if (cz_write(f, b, sizeof b) != sizeof b || cz_seek(f, 0, CZ_SEEK_SET) || cz_read(f, c, sizeof c) != sizeof c || memcmp(b, c, sizeof b))
                wrong++;
            cz_close(f);
        } else wrong++;
        beats++;
        cz_sleep_ms(3);
    }
    stop = false;
}
static void cores_main(void *arg)
{
    for (unsigned i = 0; i < sizeof mem; i++) mem[i] = (u8)(i * 31 >> 3);
    cz_thread_create("other", other, 0, 0, CZ_PRIO_NORMAL);
    u64 want = mix(4, false);
    for (int i = 0; i < 60; i++) if (mix(4, i & 1) != want) wrong++;
    stop = true;
    while (stop) cz_sleep_ms(1);
    cz_printk("cores: %u wrong, %u beats\\n", (unsigned)wrong, (unsigned)beats);
}
CZ_ELF_APP("cores", .title = "Cores", .main = cores_main);
'''


@test("elf_cores", "elf")
def elf_cores(ctx):
    """An app that computes goes to a worker core and comes home for its calls: right results, and its other
    thread works with files meanwhile.  Alone, with cz_parallel_for() of the shell beside it, and with core 0 only."""
    img = ctx.sd_image("elfcores")
    _put_apps(ctx, img, {"cores": CORES_SRC.replace("\\\\n", "\\n")})
    res = []
    with ctx.guest("elfcores", sd=img) as g:
        g.boot(15)
        g.wait_quiet(1.0, 6)
        for how in ("alone", "beside"):
            m0 = g.mark()
            g.serial("app cores\n")
            if how == "beside":
                time.sleep(0.3)
                g.cmd("cores bench", timeout=60)
            m = g.wait(r"cores: (\d+) wrong, (\d+) beats", 60, start=m0)
            check(m and m.group(1) == "0" and int(m.group(2)) > 0, f"{how}: {g.since(m0)[-600:]}")
            e = g.wait(r"elf: cores was on a worker core (\d+)", 5, start=m0)
            check(e and int(e.group(1)) > 0, f"{how}: stayed on core 0: {g.since(m0)[-300:]}")
            res.append(f"{how}: {e.group(1)} trips, {m.group(2)} file rounds")
    return "; ".join(res)


@test("elf_noquit", "elf")
def elf_noquit(ctx):
    """An app whose two threads spin, and one that waits but ignores QUIT: HOME ends both, the shell
    answers meanwhile."""
    img = ctx.sd_image("elfnoquit")
    _put_attacks(ctx, img, {"spin": (51, "0"), "ignore": (52, "0")})
    took = []
    with ctx.guest("elfnoquit", sd=img) as g:
        g.boot(15)
        g.wait_quiet(1.0, 6)
        for name, word in (("spin", "spinning"), ("ignore", "ignoring")):
            m0 = g.mark()
            g.serial(f"app {name}\n")
            check(g.wait(rf"attack: {word}", 5, start=m0, allow_fault=True), f"{name} did not start")
            time.sleep(1.0)
            t0 = time.time()
            out = g.cmd("ps")
            check(f"app:{name}" in out and time.time() - t0 < 2, f"shell while {name} runs: {out!r}")
            t0 = time.time()
            g.key("HOME")
            check(g.wait(r"did not respond, ended", 8, start=m0, allow_fault=True), f"{name} was not ended")
            check(g.wait(r"ui: app launcher started", 5, start=m0, allow_fault=True), f"{name}: no launcher")
            took.append(time.time() - t0)
            time.sleep(0.5)
            out = g.cmd("ps")
            check("app:" + name not in out and "spin2" not in out, f"threads of {name} left: {out!r}")
    return f"spinning app ended after {took[0]:.1f} s, one that ignores QUIT after {took[1]:.1f} s"


# ---------------------------------------------------------------------------- the API at EL0
class _Upper:
    """A TLS server that answers in capitals."""

    def __init__(self, cert, key):
        import socket
        import ssl
        import threading
        self.ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.ctx.load_cert_chain(cert, key)
        self.sock = socket.create_server(("127.0.0.1", 0))
        self.port = self.sock.getsockname()[1]
        threading.Thread(target=self._run, daemon=True).start()

    def _run(self):
        while True:
            try:
                c, _ = self.sock.accept()
            except OSError:
                return
            try:
                with self.ctx.wrap_socket(c, server_side=True) as t:
                    t.sendall(t.recv(100).upper())
                    t.recv(1)
            except OSError:
                pass

    def close(self):
        self.sock.close()


@test("elf_window_full", "elf")
def elf_window_full(ctx):
    """An ELF app that covers the monitor by itself (elf_full.c): cz_ui_set_window_full with the 320x170 screen
    enlarged and, with cz_ui_set_reflow, one of the monitor's proportions; the LCD's part; leaving it with the
    keys; unplugged and plugged in again (elf-full-*.png)."""
    if not ctx.czrun_has("--hdmi"):
        raise Skip("czrun has no --hdmi")
    img, out = ctx.sd_image("elffull"), ctx.artifact("full.elf")
    for cmd in ([sys.executable, os.path.join(ROOT, "tools", "mkelfapp.py"), "-B", ctx.build_dir, "-o", out,
                 os.path.join(ROOT, "tests", "integration", "elf_full.c")],
                ["mcopy", "-i", img + "@@1M", "-o", out, "::/apps/full.elf"]):
        r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=ROOT)
        check(r.returncode == 0, r.stdout[-900:])
    from PIL import Image

    def shot(name, lcd=False):
        time.sleep(1.2)
        path = ctx.artifact(f"elf-full-{name}.png")
        (g.shot if lcd else g.hshot)(path)
        return Image.open(path).convert("RGB")

    def red(im, x, y):
        """red within 3 pixels of a point near the edge"""
        x, y = x % im.width, y % im.height
        return any(p[0] > 150 and p[1] < 90 for i in range(-3, 4) for j in range(-3, 4)
                   if 0 <= x + i < im.width and 0 <= y + j < im.height for p in [im.getpixel((x + i, y + j))])

    with ctx.guest("elffull", sd=img, extra={"hdmi": "1920x1080"}) as g:
        g.boot(15)
        g.wait_quiet(1.0, 6)
        m0 = g.mark()
        g.serial("app full\n")
        check(g.wait(r"full: 320x170", 5, start=m0), "did not start")
        g.key("m")
        check(g.wait(r"full: window 1 was 0", 5, start=m0), "window full")
        im = shot("enlarged")                          # 6x: 1920x1020, 30 px of black above and below
        w, h = im.size
        check(red(im, 0, h * 30 // 1080) and not red(im, w // 2, 0), "not 320x170 enlarged over the monitor")
        m = g.mark()
        g.key("r")
        check(g.wait(r"full: 960x540", 5, start=m), "reflow: not the monitor's size")
        im = shot("reflow")
        check(red(im, 0, 0) and red(im, -1, -1) and red(im, w // 2, 0), "the app does not reach the edges")
        lcd = shot("reflow-lcd", lcd=True)
        check(red(lcd, 0, 0) and not red(lcd, -1, -1), "the LCD should show the top left part")
        g.key("v")
        lcd = shot("reflow-lcd-corner", lcd=True)
        check(red(lcd, -1, -1) and not red(lcd, 0, 0), "the LCD should show the bottom right part")
        m = g.mark()
        g.hdmi_plug(False)
        check(g.wait(r"full: 320x170", 8, start=m), "unplugged: not 320x170")
        lcd = shot("unplugged", lcd=True)
        check(red(lcd, 0, 0) and red(lcd, -1, -1), "unplugged: the LCD")
        m = g.mark()
        g.hdmi_plug(True)
        check(g.wait(r"full: 960x540", 8, start=m), "plugged in again: not over the monitor")
        im = shot("replugged")
        check(red(im, 0, 0) and red(im, -1, -1), "plugged in again: the app does not reach the edges")
        m = g.mark()
        g.key("ENTER", "alt+shift")                    # the user leaves it: the app sees that it was
        check(g.wait(r"full: 320x170", 5, start=m), "the keys do not leave full screen")
        g.key("m")
        check(g.wait(r"full: window 0 was 0", 5, start=m), "was it left?")
        g.key("r")
        check(g.wait(r"full: reflow 0 was 1", 5, start=m), "reflow off")
        g.key("ESC")
        check(g.wait(r"elf: full ended", 5, start=m0), "did not end")
        check(not g.faulted(), f"fault: {g.faulted()}")
    return "enlarged 6x, 960x540 at 2x, LCD part, unplugged and plugged in again, left with the keys"


@test("elf_api", "elf", slow=True)
def elf_api(ctx):
    """An app that asks for permissions: the question comes up (elf-perms.png), its default grants
    nothing, `elf perms` shows the state. With all granted, the API works through libcz: threads, locks,
    timers, heap, files, settings, clipboard, sound, microphone, camera, images, IMU, HTTP, TLS, crypto
    (elf_api.c), menu, input, ticks, full screen (elf-api*.png), and in a window of the HDMI desktop."""
    import shutil
    from test_net import _http_server, _net_session, _test_pki, _wait_ip
    if not shutil.which("openssl"):
        raise Fail("host has no openssl")
    root, pki = ctx.artifact("elf-www"), ctx.artifact("elf-pki")
    os.makedirs(root, exist_ok=True)
    with open(os.path.join(root, "hello.txt"), "w") as f:
        f.write("hello from the host\n")
    _test_pki(pki)
    www, tls = _http_server(root), _Upper(os.path.join(pki, "ip.pem"), os.path.join(pki, "ip.key"))
    img = ctx.sd_image("elfapi")
    out = ctx.artifact("api.elf")
    r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "mkelfapp.py"), "-B", ctx.build_dir, "-o", out,
                        "-D", f'URL="http://10.0.2.2:{www.server_address[1]}/hello.txt"', "-D", 'TLS_HOST="10.0.2.2"',
                        "-D", f"TLS_PORT={tls.port}", os.path.join(ROOT, "tests", "integration", "elf_api.c")],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=ROOT)
    check(r.returncode == 0, "mkelfapp: " + r.stdout[-900:])
    r = subprocess.run(["mcopy", "-i", img + "@@1M", "-o", out, "::/apps/api.elf"], stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True)
    check(r.returncode == 0, "mcopy: " + r.stdout)
    g = _net_session(ctx, "elfapi", sd=img)
    try:
        check(_wait_ip(ctx, g), "no DHCP lease")
        m0 = g.mark()
        g.serial("app api\n")
        time.sleep(2.0)
        g.shot(ctx.artifact("elf-perms.png"))
        check("elf: api loaded" not in g.since(m0), "the app started before the question was answered")
        g.key("ENTER")                                      # the default: no
        check(g.wait(r"elf: api loaded", 5, start=m0), "the app did not start after the question")
        check(g.wait(r"api: checked, [1-9]\d* failed", 60, start=m0), "nothing failed without permissions")
        g.key("ESC")
        check(g.wait(r"ui: app launcher started", 5, start=m0), "no launcher")
        perms = g.cmd("elf perms api")
        g.serial("app settings\n")                          # Settings > App permissions
        time.sleep(1.0)
        g.key("a")                                          # a letter jumps to the next entry with it
        g.key("ENTER")
        time.sleep(0.6)
        g.shot(ctx.artifact("elf-settings.png"))
        g.key("a")                                          # API
        g.key("ENTER")
        time.sleep(0.6)
        g.key("ENTER")                                      # the first switch: network
        time.sleep(0.4)
        g.shot(ctx.artifact("elf-settings-app.png"))
        net = g.cmd("elf perms api")
        check(net != perms and "net" in net, f"Settings changed nothing: {net!r}")
        g.key("HOME")
        time.sleep(1.0)
        g.cmd("elf allow api all")
        granted = g.cmd("elf perms api")
        check(perms != granted, f"elf perms: {perms!r} / {granted!r}")

        m0 = g.mark()
        g.serial("app api\n")
        m = g.wait(r"api: checked, (\d+) failed", 60, start=m0)
        out = g.since(m0)
        check(m, f"api did not finish: {out[-1200:]}")
        check(m.group(1) == "0" and "microphone peak" not in out, f"{re.findall(r'api: .*', out)}")
        check(g.wait(r"api: five ticks", 5, start=m0), "no ticks")
        a = ctx.artifact("elf-api.png")
        g.shot(a)
        check(image_stats(a)[0] >= 6, "the API app's screen looks empty")
        g.key("m")
        time.sleep(0.6)
        g.shot(ctx.artifact("elf-api-menu.png"))
        g.key("DOWN")
        g.key("ENTER")
        check(g.wait(r"api: menu 2", 5, start=m0), "menu")
        g.key("i")
        time.sleep(0.4)
        g.key("c")                                          # text, not an arrow
        time.sleep(0.3)
        g.shot(ctx.artifact("elf-api-input.png"))
        g.key("ENTER")
        check(g.wait(r"api: input \d+ 'abc'", 5, start=m0), f"input: {g.since(m0)[-300:]!r}")
        g.key("w")                                          # (f is an arrow)
        check(g.wait(r"api: app y 0", 5, start=m0), "full screen")
        time.sleep(0.4)
        g.shot(ctx.artifact("elf-api-full.png"))
        g.key("ESC")
        check(g.wait(r"api: bye", 5, start=m0), "Esc")
        check(g.wait(r"ui: app launcher started", 5, start=m0), "no launcher")
        time.sleep(0.5)
        g.shot(ctx.artifact("elf-api-after.png"))
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
        www.shutdown()
        www.server_close()
        tls.close()
    if ctx.czrun_has("--hdmi"):
        with ctx.guest("elfhdmi", sd=ctx.sd_image("elfhdmi"), extra={"hdmi": "1920x1080"}) as g:
            g.boot(15)
            g.wait_quiet(1.0, 6)
            m0 = g.mark()
            g.serial("app hello\n")
            check(g.wait(r"elf: hello loaded", 5, start=m0), "hello did not load on the desktop")
            time.sleep(1.5)
            a, b = ctx.artifact("elf-desktop.png"), ctx.artifact("elf-desktop-max.png")
            g.hshot(a)
            g.key("ENTER", "alt")
            time.sleep(1.5)
            g.hshot(b)
            check(image_diff(a, b) > 0.02, "maximising changed nothing")
            g.hdmi_plug(False)
            time.sleep(1.5)
            c = ctx.artifact("elf-desktop-unplugged.png")
            g.shot(c)
            check(image_stats(c)[0] >= 6, "the app is not on the LCD after unplugging")
            g.key("ESC")
            check(g.wait(r"elf: hello ended", 5, start=m0), "hello did not end")
            check(not g.faulted(), f"fault: {g.faulted()}")
    return "question asked and refused by default; the API works with permissions; window, maximised, unplugged"
