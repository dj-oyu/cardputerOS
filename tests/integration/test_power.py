"""Battery-life behaviour: idle (WFI), CPU clock, display dimming/sleep, battery gauge."""
import re
import subprocess
import time

from czlib import test, check, Skip, Fail, image_diff

PV_DISP_BACKLIGHT, PV_DISP_POWER = 20, 24
PV_PWR_CPU_MHZ, PV_PWR_IDLE = 16, 24


def _disp(g, off):
    return g.emu.u32(g.czrun.OFF_DISPLAY + off)


def _pwr(g, off):
    return g.emu.u32(g.czrun.OFF_POWER + off)


def _cpu_seconds(pid):
    out = subprocess.run(["ps", "-o", "time=", "-p", str(pid)], stdout=subprocess.PIPE, text=True).stdout.strip()
    if not out:
        return None
    parts = out.split(":")
    s = 0.0
    for p in parts:
        s = s * 60 + float(p.replace(",", "."))
    return s


@test("idle", "power")
def power_idle(ctx):
    """An idle system sleeps (WFI): QEMU host CPU use stays low; guest idle ratio and CPU clock are reported."""
    with ctx.guest("power-idle", sd=ctx.sd_image("power-idle")) as g:
        g.boot(15)
        time.sleep(3.0)                      # let boot-time work finish
        pid = g.emu.proc.pid
        c0, t0 = _cpu_seconds(pid), time.time()
        time.sleep(5.0)
        c1, t1 = _cpu_seconds(pid), time.time()
        idle = _pwr(g, PV_PWR_IDLE)
        mhz = _pwr(g, PV_PWR_CPU_MHZ)
        check(not g.faulted(), f"fault: {g.faulted()}")
    host = (c1 - c0) / (t1 - t0) if c0 is not None and c1 is not None else None
    notes = []
    if host is not None:
        notes.append(f"QEMU host CPU {host:.0%} of one core while idle")
    notes.append(f"guest idle {idle / 10:.1f}%" if idle else "guest idle ratio not reported (PV power.idle_permille=0)")
    notes.append(f"ARM clock {mhz} MHz" if mhz else "cpu_mhz not reported")
    if host is not None and host > 0.6:
        raise Fail("system is not idle (busy loop somewhere?): " + ", ".join(notes))
    if idle and idle < 800:
        raise Fail("guest idle ratio below 80%: " + ", ".join(notes))
    return ", ".join(notes)


@test("dim_sleep", "power")
def power_dim_sleep(ctx):
    """With power.dim_s=2 / power.sleep_s=4 the backlight dims, the panel sleeps, and a key wakes it."""
    ctx.require_symbols("cz_pm_state", "cz_pm_activity", what="power manager")
    sd = ctx.sd_image("power-sleep", settings=["power.dim_s=2", "power.sleep_s=4"])
    with ctx.guest("power-sleep", sd=sd) as g:
        g.boot(15)
        time.sleep(0.5)
        bl0, p0 = _disp(g, PV_DISP_BACKLIGHT), _disp(g, PV_DISP_POWER)
        time.sleep(2.8)
        bl_dim = _disp(g, PV_DISP_BACKLIGHT)
        time.sleep(3.0)
        bl_sleep, p_sleep = _disp(g, PV_DISP_BACKLIGHT), _disp(g, PV_DISP_POWER)
        g.key("SPACE")
        time.sleep(1.0)
        bl_wake, p_wake = _disp(g, PV_DISP_BACKLIGHT), _disp(g, PV_DISP_POWER)
        check(not g.faulted(), f"fault: {g.faulted()}")
    seq = f"backlight {bl0} -> dim {bl_dim} -> sleep {bl_sleep} (panel {p_sleep}) -> key {bl_wake} (panel {p_wake})"
    check(bl0 > 0, "backlight is 0 after boot: " + seq)
    check(bl_dim < bl0, "display did not dim after power.dim_s: " + seq)
    check(bl_sleep == 0 or p_sleep == 0, "display did not sleep after power.sleep_s: " + seq)
    check(bl_wake > 0 and p_wake == 1, "key press did not wake the display: " + seq)
    return seq


@test("battery", "power")
def power_battery(ctx):
    """The simulated battery level reaches the OS (`battery` command or status bar redraw)."""
    with ctx.guest("power-battery", sd=ctx.sd_image("power-battery"), battery=80) as g:
        g.boot(15)
        time.sleep(1.5)
        a = ctx.artifact("statusbar-80.png")
        g.shot(a)
        g.battery(15)
        time.sleep(3.0)
        b = ctx.artifact("statusbar-15.png")
        g.shot(b)
        out = ""
        if ctx.info.has_cmd("battery"):
            g.serial("\n")
            g.wait_quiet(0.3, 2)
            out = g.cmd("battery", timeout=6)
    if out:
        check(re.search(r"\b15\s*%", out), f"`battery` does not report 15%: {out.strip()[-200:]!r}")
        return "battery command reports 15%"
    d = image_diff(a, b)
    if d == 0.0:
        raise Skip("no battery command and the status bar did not change (no battery UI yet?)")
    return f"status bar changed ({d:.1%} of the screen) when the battery dropped 80% -> 15%"


@test("sleep_audio", "power")
def power_sleep_audio(ctx):
    """Music keeps playing while the display sleeps (power button), and a key wakes the display."""
    from czlib import wav_analysis
    from test_shell import shell_session
    ctx.require_symbols("cz_pm_state", "cz_player_play_file", what="power manager + player")
    play = ctx.require_cmd("play")
    wav = ctx.artifact("audio-sleep.wav")
    g = shell_session(ctx, "power-sleep-audio", sd=ctx.sd_image("power-sleep-audio"), audio=wav)
    try:
        g.cmd(f"{play} /sd/music/03-chiptune.mp3", timeout=8)
        time.sleep(1.0)
        g.power_button()
        time.sleep(1.0)
        p_sleep, bl_sleep = _disp(g, PV_DISP_POWER), _disp(g, PV_DISP_BACKLIGHT)
        n0 = len(g.emu.audio_frames)
        time.sleep(3.0)
        n1 = len(g.emu.audio_frames)
        g.key("SPACE")
        time.sleep(1.0)
        p_wake = _disp(g, PV_DISP_POWER)
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    secs = (n1 - n0) / 4 / 44100
    check(p_sleep == 0 or bl_sleep == 0, f"power button did not put the display to sleep (panel {p_sleep}, backlight {bl_sleep})")
    check(secs > 2.0, f"audio stopped while the display slept ({secs:.1f}s of audio in 3 s)")
    check(p_wake == 1, "key did not wake the display")
    a = wav_analysis(wav)
    return f"display asleep, {secs:.1f}s of audio in 3 s (overall {a['rms_dbfs']:.0f} dBFS); key woke the display"
