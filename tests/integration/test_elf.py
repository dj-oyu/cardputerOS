"""ELF apps (services/elf): an app in /sd/apps is listed by the launcher, starts, draws, takes keys
and leaves no memory behind; a file that is no app, a second app with the same id and an app that
needs a symbol the kernel does not export are refused without harm.  The SDK (tools/mksdk.py)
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
    """An app that calls a function the kernel does not have: built on the host (the symbol check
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
    ctx.require_symbols("cz_elfapp_scan", "cz_app_register", "cz_export_find", what="ELF apps")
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
        n = int(re.search(r"(\d+) kernel symbols are exported", g.cmd("elf exports")).group(1))
        check(n > 1000, f"only {n} exports")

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
            check(g.wait(r"elf: hello unloaded", 5, start=m0), "hello did not unload")
            check(g.wait(r"ui: app launcher started", 5, start=m0), "launcher did not come back")
            shots.append(a)
        colours, drawn = image_stats(shots[0])
        check(colours >= 6 and drawn > 0.15, f"hello screen looks empty: {colours} colours, {drawn:.2f} drawn")
        check(image_diff(shots[0], shots[1]) < 0.02, "second start looks different: globals not fresh?")
        time.sleep(0.5)
        used1 = _heap_used(g.cmd("free"))
        check(used1 <= used0 + 4, f"heap grew from {used0} to {used1} KiB after two runs")

        g.cmd("echo garbage > /sd/apps/bad.elf")
        g.cmd("cp /sd/apps/hello.elf /sd/apps/hello2.elf")
        out = g.cmd("elf scan")
        check(re.search(r"/sd/apps/bad\.elf: not an AArch64 ELF app", out), f"bad.elf: {out!r}")
        check(re.search(r"/sd/apps/hello2\.elf: the id \"hello\" is taken", out), f"hello2.elf: {out!r}")
        check(re.search(r"^2 apps in /sd/apps", out, re.M), f"count: {out!r}")
        g.cmd("rm /sd/apps/bad.elf")
        g.cmd("rm /sd/apps/hello2.elf")
        out = g.cmd("elf scan")
        check("bad.elf" not in out and "hello2.elf" not in out and re.search(r"^2 apps in /sd/apps", out, re.M),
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
    ctx.require_symbols("cz_elfapp_scan", "cz_app_quit", "cz_elfapp_where", "cz_sshd_start", what="ELF apps, SSH")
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
    check(r.returncode != 0 and "does not export" in r.stdout and "cz_no_such_function" in r.stdout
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
        check(g.wait(r"elf: sdk-demo unloaded", 5, start=m2), f"app quit: {out!r}")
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
        check(g.wait(r"elf: crash ended by force", 3, start=m3, allow_fault=True), "the app did not end alone")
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
            m0 = g.mark()
            g.serial("app hang\n")
            check(g.wait(r"hang: spinning", 5, start=m0, allow_fault=True), "hang did not start")
            time.sleep(1.0)
            t0 = time.time()
            out = g.cmd("ps")
            dt = time.time() - t0
            check("app:hang" in out and dt < 2, f"shell while it hangs: {dt:.1f} s, {out!r}")
            if how == "home":
                g.key("HOME")
            else:
                out = g.cmd("elf kill hang", expect=r"\$ ", quiet_s=1.5)
                check("cannot be ended" not in out, f"elf kill: {out!r}")
            check(g.wait(r"hang ended by force", 6, start=m0, allow_fault=True), f"{how}: hang was not ended")
            check(g.wait(r"ui: app launcher started", 5, start=m0, allow_fault=True), f"{how}: no launcher")
            time.sleep(0.8)
            out = g.cmd("ps")
            check("app:hang" not in out and "hanghelp" not in out, f"{how}: its threads are left: {out!r}")
            check("FP STATE LOST" not in g.since(m0), "FP registers lost over a preemption")
        for name in ("crash", "badptr"):
            m0 = g.mark()
            g.serial(f"app {name}\n")
            check(g.wait(rf"elf: {name} ended by force", 6, start=m0, allow_fault=True), f"{name}: not contained")
            check(g.wait(r"ui: app launcher started", 5, start=m0, allow_fault=True), f"{name}: no launcher")
            if name == "crash":
                time.sleep(0.3)
                g.shot(ctx.artifact("elf-crashed.png"))
        m0 = g.mark()
        g.serial("app hello\n")
        check(g.wait(r"elf: hello loaded", 5, start=m0, allow_fault=True), "hello does not start any more")
        time.sleep(0.5)
        g.key("ESC")
        check(g.wait(r"elf: hello unloaded", 5, start=m0, allow_fault=True), "hello did not unload")
        check("KERNEL PANIC" not in g.since(0), "panic")
    return "hang ended by HOME and by elf kill, two crashes contained, hello runs after them"


STUCK_SRC = r'''
#include <cz/elfapp.h>
#include <cz/kernel.h>
static void stuck_main(void *arg) { (void)arg; cz_irq_save(); for (;;) __asm__ volatile("nop"); }
CZ_ELF_APP("stuck", .title = "Stuck", .main = stuck_main);
'''


@test("elf_stuck", "elf")
def elf_stuck(ctx):
    """Code that hangs where it cannot be stopped (interrupts masked) does not freeze the system for
    good: after 10 s without a yield the panic path reports the place."""
    img = ctx.sd_image("elfstuck")
    _put_apps(ctx, img, {"stuck": STUCK_SRC})
    with ctx.guest("elfstuck", sd=img) as g:
        g.boot(15)
        g.wait_quiet(1.0, 6)
        m0 = g.mark()
        t0 = time.time()
        g.serial("app stuck\n")
        check(g.wait(r"KERNEL PANIC: thread 'app:stuck' hung: no yield for 1\d s at PC=[0-9a-f]+ stuck\.elf\+0x",
                     25, start=m0, allow_fault=True), "no report of the hang")
        dt = time.time() - t0
        check(9 < dt < 20, f"reported after {dt:.1f} s")
    return f"hang with interrupts masked reported after {dt:.1f} s"
