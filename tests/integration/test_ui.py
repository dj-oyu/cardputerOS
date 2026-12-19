"""UI: launcher and every registered app, captured as screenshots (build/test-artifacts/*.png)."""
import os
import time

from czlib import test, check, Skip, Fail, image_stats, image_diff

LAUNCH_CMDS = ("app", "launch", "open", "run", "start")


def _boot_ui(ctx, name, sd=None, **kw):
    ctx.require_symbols("cz_app_count", "cz_app_launch", what="UI framework")
    if ctx.czrun_has("--net"):
        # WiFi/BT simulators (czhelper) make the screens realistic (status bar, Settings > WiFi)
        import test_net
        kw.setdefault("net", True)
        kw.setdefault("extra", {"ssh_port": test_net._free_port()})
    g = ctx.guest(name, sd=sd, **kw)
    g.start()
    try:
        g.boot(15)
        g.wait_quiet(1.0, 6)
        if kw.get("net") and ctx.info.has_cmd("wifi") and "cz_wifi_connect" in ctx.info.defined:
            # join the simulated AP so the status bar / launcher show a live connection
            g.serial("wifi connect CardputerNet cardputer\n")
            g.wait(r"10\.0\.2\.\d+", 8)
            g.wait_quiet(0.5, 4)
            time.sleep(2.5)              # launcher refreshes its WiFi/battery panel periodically
        time.sleep(1.0)
    except BaseException:
        g.stop()
        raise
    return g


@test("launcher", "ui")
def ui_launcher(ctx):
    """Launcher is drawn after boot (screenshot launcher.png is not blank)."""
    g = _boot_ui(ctx, "ui-launcher", sd=ctx.sd_image("ui"))
    try:
        path = ctx.artifact("launcher.png")
        g.shot(path)
        g.key("RIGHT")
        time.sleep(0.6)
        path2 = ctx.artifact("launcher-right.png")
        g.shot(path2)
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    colours, nonbg = image_stats(path)
    check(colours >= 3 and nonbg > 0.02, f"launcher screen looks blank ({colours} colours, {nonbg:.1%} non-background)")
    moved = image_diff(path, path2)
    return f"launcher.png: {colours} colours, {nonbg:.0%} drawn; RIGHT key changed {moved:.1%} of the screen"


def _open_app_by_keys(g, first):
    """Back to the launcher (HOME, a global key), which re-selects the app opened last; move one tile
    right (except for the very first launch) and press Enter.  Over n launches this visits every
    tile once.  Returns the id of the app that started ('ui: app <id> started' log line) or None."""
    if not first:
        m0 = g.mark()
        g.key("HOME")
        g.wait(r"ui: app launcher started", 3, start=m0)
        time.sleep(0.6)
        g.key("RIGHT")
        time.sleep(0.3)
    m0 = g.mark()
    g.key("ENTER")
    m = g.wait(r"ui: app (\w+) started", 3, start=m0)
    return m.group(1) if m else None


@test("apps", "ui")
def ui_apps(ctx):
    """Every app (CZ_APP) opens and draws something different from the launcher (app-<id>.png)."""
    apps = [a for a in ctx.info.apps if a not in ("launcher",)]
    if not apps:
        raise Skip("no apps registered yet")
    launch = ctx.info.first_cmd(*LAUNCH_CMDS)
    g = _boot_ui(ctx, "ui-apps", sd=ctx.sd_image("ui-apps"))
    shots, problems, opened = [], [], []
    try:
        base = ctx.artifact("launcher-home.png")
        g.shot(base)
        todo = list(apps)
        attempts = 0
        while todo and attempts < 2 * len(apps) + 2:
            if launch:
                app = todo[0]
                m0 = g.mark()
                g.serial(f"{launch} {app}\n")
                m = g.wait(r"ui: app (\w+) started", 3, start=m0)
                started = m.group(1) if m else app
            else:
                started = _open_app_by_keys(g, attempts == 0)
            attempts += 1
            if launch:
                todo.pop(0)
            if not started or started == "launcher":
                continue
            if started not in todo and not launch:
                continue                     # already captured
            if started in todo:
                todo.remove(started)
            time.sleep(1.5)
            p = ctx.artifact(f"app-{started}.png")
            g.shot(p)
            shots.append(p)
            opened.append(started)
            if g.faulted():
                problems.append(f"{started}: FAULT {g.faulted()}")
                break
            d = image_diff(base, p)
            colours, nonbg = image_stats(p)
            if d < 0.02 or colours < 2:
                problems.append(f"{started}: screen unchanged/blank (diff {d:.1%})")
            if launch:
                g.key("HOME")                # back to the launcher (Fn+Esc / side button)
                time.sleep(0.8)
        m0 = g.mark()
        g.key("HOME")
        back = g.wait(r"ui: app launcher started", 3, start=m0)
        time.sleep(0.8)
        home = ctx.artifact("launcher-after-apps.png")
        g.shot(home)
        if not back and image_diff(base, home) > 0.25:
            problems.append("HOME does not return to the launcher (launcher-after-apps.png differs)")
    finally:
        g.stop()
    how = f"via `{launch} <id>`" if launch else "via launcher keys"
    missing = [a for a in apps if a not in opened]
    hidden = {"guidemo"}                     # selftest-only demo app
    if [m for m in missing if m not in hidden]:
        problems.append("could not open: " + ", ".join(missing))
    if problems:
        raise Fail("; ".join(problems) + f" [{how}]")
    return f"{len(shots)} apps opened {how}: " + ", ".join(opened)


def _launcher_jump(g, letter):
    """In the launcher, type a letter (selects the next app whose title starts with it), press Enter.
    Returns the started app id or None."""
    g.key(letter)
    time.sleep(0.3)
    m0 = g.mark()
    g.key("ENTER")
    m = g.wait(r"ui: app (\w+) started", 3, start=m0)
    return m.group(1) if m else None


@test("music_play", "ui")
def ui_music_play(ctx):
    """Music app: 'Play all' plays the card's /music folder (captured audio is not silent);
    screenshot app-music-playing.png."""
    from czlib import wav_analysis
    if "music" not in ctx.info.apps:
        raise Skip("no music app")
    wav = ctx.artifact("audio-musicapp.wav")
    g = _boot_ui(ctx, "ui-music", sd=ctx.sd_image("ui-music"), audio=wav)
    try:
        app = _launcher_jump(g, "m")
        check(app == "music", f"typing 'm' + Enter in the launcher opened {app!r}, not music")
        time.sleep(1.0)
        g.key("ENTER")                  # first row: "Play all"
        time.sleep(3.0)
        g.shot(ctx.artifact("app-music-playing.png"))
        time.sleep(1.0)
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    a = wav_analysis(wav)
    check(a["peak"] > 1000, f"no audio while the Music app plays (peak {a['peak']})")
    return f"playing: {a['active_s']:.1f}s audible at {a['rate']} Hz, {a['rms_dbfs']:.0f} dBFS; app-music-playing.png"


@test("terminal", "ui")
def ui_terminal(ctx):
    """Terminal app runs shell commands typed on the keyboard (screenshot app-terminal-cmd.png)."""
    if "terminal" not in ctx.info.apps:
        raise Skip("no terminal app")
    g = _boot_ui(ctx, "ui-terminal", sd=ctx.sd_image("ui-terminal"))
    try:
        app = _launcher_jump(g, "t")
        check(app == "terminal", f"typing 't' + Enter in the launcher opened {app!r}, not terminal")
        time.sleep(1.0)
        before = ctx.artifact("app-terminal.png")
        g.shot(before)
        g.type("uname -a\n")
        time.sleep(0.8)
        g.type("ls /sd/music\n")
        time.sleep(1.2)
        after = ctx.artifact("app-terminal-cmd.png")
        g.shot(after)
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    d = image_diff(before, after)
    check(d > 0.01, f"typing commands did not change the terminal screen (diff {d:.1%})")
    return f"commands typed, screen changed {d:.0%}"
