"""MMAL shell commands on emulated platforms (VCHIQ has no VideoCore here).

The real-hardware side of MMAL is exercised manually and recorded in
docs/HW_BRINGUP.md; what integration can prove headlessly is that the client
degrades cleanly: commands exist, report `emulated` / `-CZ_ENODEV` honestly,
and leave boot, the shell and the guest alive.
"""
import re

from czlib import test, check, Fail

UNAVAIL_RX = re.compile(r"emulated|no VideoCore|-CZ_ENODEV|unavailable", re.I)
FAULT_RX = re.compile(r"fault|panic|FAR=0", re.I)


def mmal_session(ctx, name="mmal-emu"):
    """Boot a guest and wait for the serial shell to answer."""
    ctx.require_symbols("cz_shell_run", "cz_mmal_init", what="mmal")
    g = ctx.guest(name, sd=ctx.sd_image("mmal"))
    g.start()
    try:
        g.boot(15)
        g.wait_quiet(0.8, 6)
        m0 = g.mark()
        g.serial("\n")
        g.wait(r"\S", 3, start=m0)
        g.wait_quiet(0.4, 3)
        if not g.since(m0).strip():
            raise Fail("serial shell does not answer before the MMAL checks")
        return g
    except BaseException:
        g.stop()
        raise


@test("mmal-emu", "shell")
def mmal_emu_commands(ctx):
    """`mmal version`, `status` and `close` report cleanly with no VideoCore here."""
    if not ctx.info.has_cmd("mmal"):
        raise Fail("the mmal command is not registered")
    g = mmal_session(ctx)
    transcript = []
    bad = []
    try:
        out = g.cmd("mmal version", timeout=8)
        transcript.append(out)
        body = out[len("mmal version"):]
        # The build pins protocol 15/10 itself, so a protocol line is printed;
        # it must say plainly that nothing on the other side answered.
        if not re.search(r"major=\d+", body) or not UNAVAIL_RX.search(body):
            bad.append(f"`mmal version` did not report an emulated protocol: {body.strip()[:200]!r}")

        out = g.cmd("mmal status", timeout=8)
        transcript.append(out)
        if FAULT_RX.search(out[len("mmal status"):]):
            bad.append(f"`mmal status` faulted: {out[-200:]!r}")

        out = g.cmd("mmal probe", timeout=12)
        transcript.append(out)
        body = out[len("mmal probe"):]
        # Probe must stay honest with no firmware peer: it reports what failed
        # instead of pretending anything was created or connected.
        if not (UNAVAIL_RX.search(body) or re.search(r"FAIL|failed|ENOENT|-19|ENODEV", body)):
            bad.append(f"`mmal probe` neither degraded nor failed honestly: {body.strip()[:200]!r}")
        if re.search(r"tunnel connect\s+ok|connected", body, re.I):
            bad.append("`mmal probe` claims a tunnel that cannot exist without firmware")

        out = g.cmd("mmal close", timeout=8)
        transcript.append(out)

        check(g.alive() and not g.faulted(), f"guest died during MMAL checks: {g.faulted()}")
    finally:
        g.stop()
        with open(ctx.artifact("mmal-transcript.txt"), "w") as f:
            f.write("\n".join(transcript))
    if bad:
        raise Fail("; ".join(bad))
    return "mmal commands degrade cleanly on emulated platforms (version/status/probe/close)"


@test("mmal-quiet", "shell")
def mmal_boot_quiet(ctx):
    """Booting never opens the MMAL service: nothing about it appears in the log."""
    g = ctx.guest("mmal-quiet")
    g.start()
    try:
        g.boot(15)
        g.wait_quiet(1.5, 6)
        log = g.log
        check(not g.faulted(), f"fault after boot: {g.faulted()}")
        # Lazy by design: no service traffic at boot, so no 'mmal' lines.
        hits = [ln for ln in log.splitlines() if re.search(r"\bmmal\b", ln, re.I)]
        check(not hits, f"boot opened MMAL traffic unasked: {hits[:4]}")
    finally:
        g.stop()
    return "no MMAL service or traffic at boot (lazy open only)"
