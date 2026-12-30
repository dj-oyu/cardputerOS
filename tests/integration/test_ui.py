"""UI: launcher and every registered app, captured as screenshots (build/test-artifacts/*.png)."""
import os
import re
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
    # jsview shows the script that `jsapp` names, and ends at once without one
    apps = [a for a in ctx.info.apps if a not in ("launcher", "jsview")]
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


@test("desktop", "ui")
def ui_desktop(ctx):
    """HDMI desktop (czrun --hdmi): running apps get windows; root menu, Alt+Tab, Alt+Enter,
    Alt+Q, the LCD mirror, unplug (focused app back on the LCD) and plug in again (desktop-*.png)."""
    ctx.require_symbols("wm_start", "cz_hdmi_info", what="HDMI desktop")
    if not ctx.czrun_has("--hdmi"):
        raise Skip("czrun has no --hdmi")
    g = _boot_ui(ctx, "ui-desktop", sd=ctx.sd_image("ui-desktop"), net=False, extra={"hdmi": "1920x1080"})
    try:
        info = g.cmd("wm", expect=r"desktop: \d+x\d+ logical")
        check("scale 2" in info, f"1080p should get scale 2: {info!r}")
        home = ctx.artifact("desktop-home.png")
        check(g.hshot(home) is not None, "HDMI output is off after boot")
        for app in ("settings", "files"):
            m0 = g.mark()
            g.cmd(f"app {app}")
            check(g.wait(rf"ui: app {app} started", 4, start=m0), f"{app} did not start")
            time.sleep(0.8)
        info = g.cmd("wm", expect=r"\* files")
        check(all(a in info for a in ("launcher", "settings", "files")), f"three windows expected: {info!r}")
        windows = ctx.artifact("desktop-windows.png")
        g.hshot(windows)
        lcd = ctx.artifact("desktop-lcd-mirror.png")
        g.shot(lcd)
        # root menu: HOME opens it, a letter jumps to an app, Enter starts it
        g.key("HOME")
        time.sleep(0.6)
        g.key("t")
        time.sleep(0.3)
        menu = ctx.artifact("desktop-menu.png")
        g.hshot(menu)
        m0 = g.mark()
        g.key("ENTER")
        started = g.wait(r"ui: app (\w+) started", 4, start=m0)
        check(started, "Enter in the root menu started nothing")
        time.sleep(0.8)
        # Alt+Tab brings the bottom window up, Alt+Enter maximises it
        g.key("TAB", "alt")
        time.sleep(0.6)
        info = g.cmd("wm", expect=r"\* launcher")
        g.key("ENTER", "alt")
        time.sleep(1.0)
        info = g.cmd("wm", expect=r"\* launcher .* max")
        maxed = ctx.artifact("desktop-max.png")
        g.hshot(maxed)
        g.key("ENTER", "alt")
        time.sleep(0.5)
        # Alt+Q closes the focused window
        m0 = g.mark()
        g.key("q", "alt")
        check(g.wait(r"ui: app launcher exited", 4, start=m0), "Alt+Q did not close the launcher")
        time.sleep(0.5)
        info = g.cmd("wm")
        check("launcher" not in info, f"launcher window still listed: {info!r}")
        # unplug: the desktop goes, the focused app stays on the LCD
        m0 = g.mark()
        g.hdmi_plug(False)
        check(g.wait(r"wm: desktop stopped", 5, start=m0), "unplugging did not stop the desktop")
        time.sleep(1.0)
        unplugged = ctx.artifact("desktop-unplugged-lcd.png")
        g.shot(unplugged)
        check("desktop: off" in g.cmd("wm"), "wm still reports a desktop")
        m0 = g.mark()
        g.hdmi_plug(True)
        check(g.wait(r"wm: desktop \d+x\d+", 5, start=m0), "plugging in again did not start the desktop")
        time.sleep(1.0)
        info = g.cmd("wm", expect=r"\* \w+")
        replug = ctx.artifact("desktop-replugged.png")
        check(g.hshot(replug) is not None, "no picture after plugging in again")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    colours, nonbg = image_stats(windows)
    check(colours >= 20, f"desktop looks blank ({colours} colours)")
    check(image_diff(home, windows) > 0.02, "opening two apps did not change the desktop")
    check(image_diff(windows, menu) > 0.01, "the root menu did not appear")
    lc, ln = image_stats(lcd)
    check(lc >= 3 and ln > 0.05, f"the LCD does not mirror the focused window ({lc} colours)")
    lu, nu = image_stats(unplugged)
    check(lu >= 3 and nu > 0.02, "the LCD is blank after unplugging")
    return (f"3 windows + menu ({started.group(1)} started from it), Alt+Tab/Enter/Q, unplug/replug; "
            f"{colours} colours on the desktop")


@test("desktop-sleep", "ui")
def ui_desktop_sleep(ctx):
    """Display sleep with a monitor that drops HPD when its signal goes: the output stays off, and the windows are
    still there after the wake (desktop-sleep-wake.png).  Really unplugged meanwhile: the desktop stops at the wake.
    Plugged in while asleep: the display wakes."""
    ctx.require_symbols("wm_start", "cz_hdmi_info", what="HDMI desktop")
    if not ctx.czrun_has("--hdmi"):
        raise Skip("czrun has no --hdmi")
    g = _boot_ui(ctx, "ui-desktop-sleep", sd=ctx.sd_image("ui-desktop-sleep"), net=False, extra={"hdmi": "1920x1080"})
    off = ctx.artifact("desktop-sleep-off.png")

    def state():
        return re.search(r"state\s+(\w+)", g.cmd("power", expect=r"state\s+\w+")).group(1)
    try:
        for app in ("settings", "files"):
            g.cmd(f"app {app}")
            time.sleep(0.8)
        m0 = g.mark()
        g.cmd("power sleep")
        time.sleep(0.5)
        for on in (False, True, False, True):                  # standby: HPD comes and goes
            g.hdmi_plug(on)
            time.sleep(0.6)
        check(state() == "sleep", "HPD changes woke the display")
        check(g.hshot(off) is None, "the HDMI output came on while the display sleeps")
        g.cmd("power wake")
        check(g.wait(r"hdmi: output back on: same sink", 4, start=m0), "no look at the sink after the wake")
        time.sleep(0.8)
        check("desktop stopped" not in g.since(m0), "the desktop was torn down by the sleep")
        info = g.cmd("wm", expect=r"\* files")
        check(all(a in info for a in ("launcher", "settings", "files")), f"windows lost: {info!r}")
        check(g.hshot(ctx.artifact("desktop-sleep-wake.png")) is not None, "no picture after the wake")
        # a short drop right after a wake is not an unplug either
        g.cmd("power sleep")
        time.sleep(0.5)
        g.cmd("power wake")
        g.hdmi_plug(False)
        time.sleep(0.6)
        g.hdmi_plug(True)
        time.sleep(2.0)
        check("desktop stopped" not in g.since(m0), "a short drop after the wake stopped the desktop")
        # unplugged while asleep
        g.cmd("power sleep")
        time.sleep(0.5)
        g.hdmi_plug(False)
        time.sleep(0.6)
        m1 = g.mark()
        g.cmd("power wake")
        check(g.wait(r"wm: desktop stopped", 6, start=m1), "unplugged while asleep: the desktop is still there")
        # plugged in while asleep, without a desktop
        g.cmd("power sleep")
        time.sleep(0.5)
        m1 = g.mark()
        g.hdmi_plug(True)
        check(g.wait(r"wm: desktop \d+x\d+", 6, start=m1), "no desktop after plugging in")
        check(state() == "active", "plugging a monitor in did not wake the display")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return "windows kept, output off while asleep, unplug and plug noticed"


@test("desktop-workspaces", "ui")
def ui_desktop_workspaces(ctx):
    """HDMI desktop workspaces: Alt+2 shows an empty one (no focus, the LCD says so), an app
    started there stays there, Alt+Shift+N sends a window, Ctrl+Alt+Right goes along, the pager
    takes a click and a dropped title bar, `app ID` goes to the app's workspace, closing the
    last window of a workspace stays on it (desktop-ws-*.png)."""
    ctx.require_symbols("wm_start", "wm_focus_none", what="HDMI desktop workspaces")
    if not ctx.czrun_has("--hdmi"):
        raise Skip("czrun has no --hdmi")
    g = _boot_ui(ctx, "ui-desktop-ws", sd=ctx.sd_image("ui-desktop-ws"), net=False, extra={"hdmi": "1920x1080"})

    def ws():
        m = re.search(r"workspace (\d+) of (\d+)", g.cmd("wm ws", expect=r"workspace \d+"))
        return int(m.group(1)) if m else 0

    def win_ws(app):
        m = re.search(rf"(?m)^([* ]) {app}\s.* ws (\d+)", g.cmd("wm", expect=r"workspace \d+ of"))
        return (int(m.group(2)), m.group(1) == "*") if m else (0, False)

    try:
        g.cmd("wm", expect=r"workspace 1 of 4")
        m0 = g.mark()
        g.cmd("app settings")
        check(g.wait(r"ui: app settings started", 4, start=m0), "settings did not start")
        time.sleep(0.8)
        one = ctx.artifact("desktop-ws-1.png")
        g.hshot(one)
        # Alt+2: an empty workspace, nothing focused, the LCD shows a card
        g.key("2", "alt")
        time.sleep(0.8)
        check(ws() == 2, "Alt+2 did not show workspace 2")
        check("no window has the focus" in g.cmd("wm"), "a window kept the focus on an empty workspace")
        check("*" not in g.cmd("app list"), "an app is still in the foreground")
        empty = ctx.artifact("desktop-ws-2-empty.png")
        g.hshot(empty)
        card = ctx.artifact("desktop-ws-2-lcd.png")
        g.shot(card)
        # an app started here gets its window here
        m0 = g.mark()
        g.cmd("app files")
        check(g.wait(r"ui: app files started", 4, start=m0), "files did not start")
        time.sleep(0.8)
        check(win_ws("files") == (2, True), f"files should be focused on workspace 2: {g.cmd('wm')!r}")
        # Alt+Shift+3: sent away, workspace 2 is empty again
        g.key("3", "alt+shift")
        time.sleep(0.6)
        check(win_ws("files")[0] == 3 and ws() == 2, f"Alt+Shift+3 did not send files: {g.cmd('wm')!r}")
        # Ctrl+Alt+Right: workspace 3 with files focused
        g.key("RIGHT", "ctrl+alt")
        time.sleep(0.6)
        check(ws() == 3 and win_ws("files") == (3, True), f"Ctrl+Alt+Right: {g.cmd('wm')!r}")
        # `app settings`: back to its workspace
        g.cmd("app settings")
        time.sleep(0.6)
        check(ws() == 1 and win_ws("settings") == (1, True), f"app settings did not go to workspace 1: "
              f"{g.cmd('wm')!r}")
        # the pager (shell mouse, logical pixels): 37 x 20 boxes 3 apart from x 82
        g.cmd("mouse at 220 527")
        g.cmd("mouse click")
        time.sleep(0.6)
        check(ws() == 4, "a click on the pager's fourth box did not show workspace 4")
        g.key("1", "alt")
        time.sleep(0.6)
        # drag the Settings title bar onto box 2: the window goes there
        info = g.cmd("wm", expect=r"\* settings")
        m = re.search(r"(?m)^\* settings\s+\S+\s+(\d+),(\d+)", info)
        check(m, f"no settings window: {info!r}")
        tx, ty = int(m.group(1)) // 2 + 60, int(m.group(2)) // 2 + 8
        g.cmd(f"mouse at {tx} {ty}")
        g.cmd("mouse down left")
        g.cmd("mouse at 300 400")
        g.cmd("mouse at 140 527")
        g.cmd("mouse up left")
        time.sleep(0.6)
        check(win_ws("settings")[0] == 2, f"dropping the title bar on box 2 did not send it: {g.cmd('wm')!r}")
        pager = ctx.artifact("desktop-ws-pager.png")
        g.hshot(pager)
        # close the only window of workspace 3: we stay there
        g.key("3", "alt")
        time.sleep(0.6)
        m0 = g.mark()
        g.key("q", "alt")
        check(g.wait(r"ui: app files exited", 4, start=m0), "Alt+Q did not close files")
        time.sleep(0.6)
        check(ws() == 3 and "no window has the focus" in g.cmd("wm"), f"closing the last window left "
              f"workspace 3: {g.cmd('wm')!r}")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    check(image_diff(one, empty) > 0.02, "workspace 2 looks like workspace 1")
    lc, ln = image_stats(card)
    check(lc >= 3 and ln > 0.02, "the LCD card of an empty workspace is blank")
    return "Alt+N, Alt+Shift+N, Ctrl+Alt+Right, app ID, pager click and drop, empty workspace kept"


def _column_runs(path, x, y0, y1):
    """Mean length of the runs of equal pixels down column x (rows y0..y1)."""
    from czlib import read_png
    _, _, rows = read_png(path)
    px = [rows[y][x * 3:x * 3 + 3] for y in range(y0, min(y1, len(rows)))]
    runs = 1 + sum(1 for a, b in zip(px, px[1:]) if a != b)
    return len(px) / runs, px


@test("desktop-home-close", "ui")
def ui_desktop_home_close(ctx):
    """Closing the Home window on the HDMI desktop brings a new one; doing it four times in two
    seconds still does (the launcher is not taken for a broken one: the built-in "Apps" menu
    must not replace it)."""
    ctx.require_symbols("wm_start", what="HDMI desktop")
    if not ctx.czrun_has("--hdmi"):
        raise Skip("czrun has no --hdmi")
    g = _boot_ui(ctx, "ui-desktop-home", sd=ctx.sd_image("ui-desktop-home"), net=False,
                 extra={"hdmi": "1920x1080"})
    try:
        g.cmd("wm", expect=r"workspace 1 of 4")
        m0 = g.mark()
        for _ in range(4):
            g.serial("wm close\n")             # not g.cmd: its wait for quiet would space them out
            time.sleep(0.4)
        time.sleep(1.5)
        check(len(re.findall(r"ui: app launcher started", g.log[m0:])) >= 4, "Home did not come back each time")
        check("ui.menu" not in g.log[m0:], "the built-in Apps menu replaced the launcher")
        check(re.search(r"(?m)^\* launcher\s", g.cmd("app list")), "Home is not in the foreground")
        shot = ctx.artifact("desktop-home-close.png")
        g.hshot(shot)
    finally:
        g.stop()
    return "Home closed 4 times in 2 s: a new Home each time, no fallback menu"


@test("desktop-scale", "ui")
def ui_desktop_scale(ctx):
    """Settings > Display > Scale (HiDPI) on the HDMI desktop: the menu picks 3x and the desktop is
    rebuilt at 640x360 around the same windows, Left steps 2.5x, 2x, 1.75x, 1.5x, 1.25x, 1x, Auto; then the
    menu picks 1.5x (1280x720 drawn at 2x and shrunk), where a tablet drags a window by monitor pixels.
    The wallpaper has no bands down a column, also after the shrink (desktop-wallpaper.png,
    desktop-scale3.png, desktop-scale150.png)."""
    ctx.require_symbols("wm_start", "cz_ui_desktop_info", what="HDMI desktop scale")
    if not ctx.czrun_has("--hdmi"):
        raise Skip("czrun has no --hdmi")
    g = _boot_ui(ctx, "ui-desktop-scale", sd=ctx.sd_image("ui-desktop-scale"), net=False,
                 extra={"hdmi": "1920x1080", "mouse": "tablet"})
    try:
        info = g.cmd("wm", expect=r"wallpaper: ")
        check("scale 2" in info and "wallpaper: 1920x" in info, f"1080p: scale 2 and a painted wallpaper: {info!r}")
        wall = ctx.artifact("desktop-wallpaper.png")
        check(g.hshot(wall) is not None, "HDMI output is off after boot")
        # a column left of every window, above the taskbar (the shot is half size, nearest)
        run, px = _column_runs(wall, 30, 20, 495)
        check(run < 4, f"the wallpaper has bands: runs of {run:.1f} equal pixels down a column")
        top = sum(p[2] for p in px[:40]) / 40
        bottom = sum(p[2] for p in px[-40:]) / 40
        check(top > bottom + 20, f"the sky should darken downwards (blue {top:.0f} at the top, {bottom:.0f} at the bottom)")
        m0 = g.mark()
        g.cmd("app settings")
        check(g.wait(r"ui: app settings started", 4, start=m0), "settings did not start")
        time.sleep(1.0)
        g.key("ENTER")                    # Display
        time.sleep(0.8)
        for _ in range(8):                # Brightness .. Desktop on HDMI, Scale (HiDPI)
            g.key("DOWN")
        time.sleep(0.5)
        g.key("ENTER")                    # the scale menu: Auto, 1x, 1.25x, 1.5x, 1.75x, 2x, 2.5x, 3x, 4x
        time.sleep(0.8)
        menu = ctx.artifact("desktop-scale-menu.png")
        g.shot(menu)
        for _ in range(7):
            g.key("DOWN")
        m0 = g.mark()
        g.key("ENTER")
        check(g.wait(r"wm: desktop 640x360 \(scale 3\)", 8, start=m0), "picking 3x did not rebuild the desktop")
        time.sleep(1.0)
        info = g.cmd("wm", expect=r"\* settings")
        m = re.search(_WIN_RE, info)
        check("scale 3" in info and m and m.group(8) == "3", f"the windows should follow (k=3): {info!r}")
        check("launcher" in info, f"the other window was lost: {info!r}")
        big = ctx.artifact("desktop-scale3.png")
        g.hshot(big)
        check(re.search(r"(?m)^3\s*$", g.cmd("cfg get wm.scale")), "wm.scale is not 3")
        steps = []
        for want in (r"768x432 \(scale 2\.5, drawn at 3x", r"960x540 \(scale 2\)", r"1097x617 \(scale 1\.75,",
                     r"1280x720 \(scale 1\.5,", r"1536x864 \(scale 1\.25,", r"1920x1080 \(scale 1\)",
                     r"960x540 \(scale 2\)"):
            m0 = g.mark()
            g.key("LEFT")                 # 3x -> 2.5x -> 2x -> 1.75x -> 1.5x -> 1.25x -> 1x -> Auto
            check(g.wait(rf"wm: desktop {want}", 10, start=m0), f"Left did not give {want}")
            steps.append(want.split(" ")[0])
            time.sleep(0.8)
        check(re.search(r"(?m)^0\s*$", g.cmd("cfg get wm.scale")), "wm.scale is not back to 0 (Auto)")
        # 1.5x from the menu: 1280x720 logical, drawn at 2x into 2560x1440 and shrunk to the monitor
        g.key("ENTER")
        time.sleep(0.8)
        for _ in range(3):
            g.key("DOWN")
        m0 = g.mark()
        g.key("ENTER")
        check(g.wait(r"wm: desktop 1280x720 \(scale 1\.5, drawn at 2x into 2560x1440\)", 10, start=m0),
              "picking 1.5x did not rebuild the desktop")
        time.sleep(1.0)
        info = g.cmd("wm", expect=r"fractional: ")
        check("shrunk to 1920x1080" in info, f"1.5x should shrink to the monitor: {info!r}")
        check(re.search(r"(?m)^1\.5\s*$", g.cmd("cfg get wm.scale")), "wm.scale is not 1.5")
        frac = ctx.artifact("desktop-scale150.png")
        check(g.hshot(frac) is not None, "no picture at 1.5x")
        run2, _ = _column_runs(frac, 30, 20, 495)
        check(run2 < 4, f"bands after the shrink: runs of {run2:.1f} equal pixels")
        # the tablet works in monitor pixels: a title drag of (150, 90) moves the window (200, 120)
        # in the 2x buffer
        m = re.search(_WIN_RE, info)
        check(m and m.group(1) == "*", f"no focused window: {info!r}")
        fx, fy = int(m.group(4)), int(m.group(5))
        hx, hy = (fx + 100) * 1920 // 2560, (fy + 20) * 1080 // 1440
        g.mouse(f"at {hx} {hy}")
        time.sleep(0.3)
        g.mouse("down")
        g.mouse(f"at {hx + 150} {hy + 90}")
        time.sleep(0.3)
        g.mouse("up")
        time.sleep(0.8)
        m2 = re.search(_WIN_RE, g.cmd("wm"))
        dx, dy = int(m2.group(4)) - fx, int(m2.group(5)) - fy
        check(abs(dx - 200) <= 3 and abs(dy - 120) <= 3, f"the drag moved the window by {dx},{dy}, not 200,120")
        dragged = ctx.artifact("desktop-scale150-dragged.png")
        g.hshot(dragged)
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    colours, _ = image_stats(big)
    check(colours >= 20, f"the 3x desktop looks blank ({colours} colours)")
    return (f"3x from the menu (640x360, k=3), Left: {' -> '.join(steps)}; 1.5x (2560x1440 -> 1920x1080), "
            f"drag {dx},{dy}; wallpaper runs {run:.1f} / {run2:.1f} px")


# ---------------------------------------------------------------------------- mouse
_WIN_RE = (r"(?m)^([* ]) (\w+)\s+(.+?)\s+(\d+),(\d+)\s+(\d+)x(\d+) k=(\d+) client (\d+),(\d+) y0 (\d+)"
           r"(?: ws \d+)?( max)?( min)?( full)?(?: view (\d+),(\d+) (\d+)x(\d+))?(?: app (\d+)x(\d+))?\s*$")


def _windows(g):
    """`wm` -> (desktop scale, logical height, {app id: window})."""
    out = g.cmd("wm", expect=r"desktop: \d+x\d+")
    m = re.search(r"desktop: (\d+)x(\d+) logical, scale (\d+)", out)
    check(m, f"no desktop: {out!r}")
    wins = {}
    for w in re.finditer(_WIN_RE, out):
        wins[w.group(2)] = {"focus": w.group(1) == "*", "title": w.group(3).strip(), "x": int(w.group(4)),
                            "y": int(w.group(5)), "w": int(w.group(6)), "h": int(w.group(7)),
                            "k": int(w.group(8)), "cx": int(w.group(9)), "cy": int(w.group(10)),
                            "y0": int(w.group(11)), "max": bool(w.group(12)), "min": bool(w.group(13)),
                            "full": bool(w.group(14)),
                            "view": tuple(int(v) for v in w.group(15, 16, 17, 18)) if w.group(15) else None,
                            "app": (int(w.group(19)), int(w.group(20))) if w.group(19) else (320, 170)}
    return int(m.group(3)), int(m.group(2)), wins


@test("mouse", "ui")
def ui_mouse(ctx):
    """USB tablet on the HDMI desktop (czrun --mouse): the HID driver binds it; drag a title bar,
    click a Settings row in the window (and right-click back), double-click to maximise, the
    minimise / taskbar / close buttons, the Apps menu (mouse-*.png)."""
    ctx.require_symbols("wm_start", "wm_pointer", "cz_pointer_report", what="mouse on the HDMI desktop")
    if not ctx.czrun_has("--hdmi") or not ctx.czrun_has("--mouse"):
        raise Skip("czrun has no --hdmi / --mouse")
    g = _boot_ui(ctx, "ui-mouse", sd=ctx.sd_image("ui-mouse"), net=False,
                 extra={"hdmi": "1920x1080", "mouse": "tablet"})
    try:
        check(re.search(r"usb-hid: usb \d+: .*tablet", g.log), "the HID driver did not bind QEMU's tablet")
        m0 = g.mark()
        g.cmd("app settings")
        check(g.wait(r"ui: app settings started", 4, start=m0), "settings did not start")
        time.sleep(1.0)
        d, lh, wins = _windows(g)
        s = wins.get("settings")
        check(s and s["focus"], f"settings window not focused: {wins}")
        tb = s["y"] + 11 * d                          # middle of the title bar
        # hover: the cursor appears where the tablet points
        g.mouse(f"at {s['x'] + 120 * d} {tb}")
        time.sleep(0.4)
        st = g.cmd("mouse", expect=r"cursor:")
        check(re.search(rf"cursor: desktop {s['x'] // d + 120},{tb // d} \(shown\)", st), f"cursor: {st!r}")
        # drag the title bar by (+200, +100) physical pixels
        g.mouse("down left")
        time.sleep(0.2)
        g.mouse(f"at {s['x'] + 120 * d + 200} {tb + 100}")
        time.sleep(0.3)
        g.mouse("up left")
        time.sleep(0.5)
        _, _, wins = _windows(g)
        s2 = wins["settings"]
        check((s2["x"], s2["y"]) == (s["x"] + 200, s["y"] + 100), f"drag moved {s} to {s2}")
        s = s2
        dragged = ctx.artifact("mouse-dragged.png")
        g.hshot(dragged)
        # a click on the "Sound" row (the 4th) opens that page in the window
        row_y = 13 + 3 * 18 + 9                       # appkit: AK_LIST_Y + 3 rows, middle
        g.mouse(f"at {s['cx'] + 60 * s['k']} {s['cy'] + (row_y - s['y0']) * s['k']}")
        time.sleep(0.2)
        g.mouse("click")
        time.sleep(1.0)
        _, _, wins = _windows(g)
        check(wins["settings"]["title"] == "Sound", f"the click did not open Sound: {wins['settings']}")
        page = ctx.artifact("mouse-sound-page.png")
        g.hshot(page)
        g.mouse("click right")
        time.sleep(0.8)
        _, _, wins = _windows(g)
        check(wins["settings"]["title"] == "Settings", f"right click did not go back: {wins['settings']}")
        # double click on the title: maximised; again: back
        g.mouse(f"at {s['x'] + 120 * d} {tb + 100}")
        time.sleep(0.2)
        g.mouse("dclick")
        time.sleep(0.8)
        _, _, wins = _windows(g)
        check(wins["settings"]["max"], f"double click did not maximise: {wins['settings']}")
        tbm = wins["settings"]["y"] + 11 * d
        g.mouse(f"at {wins['settings']['x'] + 120 * d} {tbm}")
        time.sleep(0.2)
        g.mouse("dclick")
        time.sleep(0.8)
        _, _, wins = _windows(g)
        s = wins["settings"]
        check(not s["max"], f"double click did not restore: {s}")
        # title buttons: minimise, then the task button brings it back
        x1 = (s["x"] + s["w"]) // d - 1
        xc = x1 - 16
        xm, xn = xc - 18, xc - 36
        ty = s["y"] + 11 * d
        g.mouse(f"at {(xn + 4) * d} {ty}")
        time.sleep(0.2)
        g.mouse("click")
        time.sleep(0.8)
        _, _, wins = _windows(g)
        check(wins["settings"]["min"], f"the minimise button did not: {wins['settings']}")
        g.mouse(f"at {290 * d} {(lh - 14) * d}")       # taskbar: the first task button (after the pager)
        time.sleep(0.2)
        g.mouse("click")
        time.sleep(0.8)
        _, _, wins = _windows(g)
        restored = [a for a, w in wins.items() if w["focus"] and not w["min"]]
        check(restored, f"the task button focused nothing: {wins}")
        # Apps button: the menu opens; "Show desktop" minimises everything
        g.mouse(f"at {30 * d} {(lh - 14) * d}")
        time.sleep(0.2)
        g.mouse("click")
        time.sleep(0.8)
        menu = ctx.artifact("mouse-menu.png")
        g.hshot(menu)
        g.mouse(f"at {60 * d} {(lh - 71) * d}")
        time.sleep(0.3)
        g.mouse("click")
        time.sleep(0.8)
        _, _, wins = _windows(g)
        check(all(w["min"] for w in wins.values()), f"Show desktop left windows up: {wins}")
        # close: bring settings back and press its close mark
        g.cmd("app settings")
        time.sleep(1.0)
        _, _, wins = _windows(g)
        s = wins["settings"]
        x1 = (s["x"] + s["w"]) // d - 1
        m0 = g.mark()
        g.mouse(f"at {(x1 - 12) * d} {s['y'] + 11 * d}")
        time.sleep(0.2)
        g.mouse("click")
        check(g.wait(r"ui: app settings exited", 4, start=m0), "the close button did not close settings")
        info = g.cmd("mouse", expect=r"pointing devices: 1")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    check(image_diff(dragged, menu) > 0.01, "the Apps menu did not appear")
    clicks = re.search(r"clicks (\d+)", info)
    return f"drag, row click + right click, dclick max/restore, min/task/Apps/Show desktop/close; {clicks.group(1)} clicks"


@test("desktop-resize", "ui")
def ui_desktop_resize(ctx):
    """HDMI desktop windows of any size: drag the corner (proportions free, bars beside the app), the
    left edge, a click lands on the right row of the shrunk app, Alt+= / Alt+-, `wm size`, maximise
    fills the work area; full screen by Alt+Shift+Enter, Alt+F11 and the Apps menu covers the task
    bar and gives the size back; a new desktop scale keeps the proportions (desktop-resize-*.png)."""
    ctx.require_symbols("wm_start", "wm_pointer", what="window sizes on the HDMI desktop")
    if not ctx.czrun_has("--hdmi") or not ctx.czrun_has("--mouse"):
        raise Skip("czrun has no --hdmi / --mouse")
    g = _boot_ui(ctx, "ui-desktop-resize", sd=ctx.sd_image("ui-desktop-resize"), net=False,
                 extra={"hdmi": "1920x1080", "mouse": "tablet"})

    def win():
        return _windows(g)[2]["settings"]

    def drag(x0, y0, x1, y1, shot=None):
        g.mouse(f"at {x0} {y0}")
        time.sleep(0.2)
        g.mouse("down left")
        g.mouse(f"at {(x0 + x1) // 2} {(y0 + y1) // 2}")
        g.mouse(f"at {x1} {y1}")
        time.sleep(0.5)
        if shot:
            g.hshot(shot)
        g.mouse("up left")
        time.sleep(0.8)

    try:
        m0 = g.mark()
        g.cmd("app settings")
        check(g.wait(r"ui: app settings started", 4, start=m0), "settings did not start")
        time.sleep(1.0)
        s = win()
        check((s["w"], s["h"], s["k"], s["view"]) == (644, 362, 2, None), f"a new window: {s}")
        # the bottom right corner: +300, +300 leaves bars above and below the app
        during = ctx.artifact("desktop-resize-during.png")
        x, y = s["x"] + s["w"] - 1, s["y"] + s["h"] - 1
        drag(x, y, x + 300, y + 300, during)
        a = win()
        check((a["x"], a["y"]) == (s["x"], s["y"]) and abs(a["w"] - 944) <= 2 and abs(a["h"] - 662) <= 2,
              f"the corner: {s} -> {a}")
        check(a["k"] == 3 and a["view"] and a["view"][2] == a["w"] - 4 and a["view"][3] < a["h"] - 46,
              f"the app should fill the width, drawn at 3x: {a}")
        after = ctx.artifact("desktop-resize-corner.png")
        g.hshot(after)
        # a click on the "Sound" row (the 4th) of the shrunk app
        vx, vy, vw, vh = a["view"]
        row_y = 13 + 3 * 18 + 9
        g.mouse(f"at {vx + 60 * vw // 320} {vy + (row_y - a['y0']) * vw // 320}")
        g.mouse("click")
        time.sleep(1.0)
        check(win()["title"] == "Sound", f"the click did not open Sound: {win()}")
        g.key("ESC")
        time.sleep(0.6)
        # the left edge: the right one stays
        drag(a["x"], a["y"] + 300, a["x"] - 100, a["y"] + 300)
        b = win()
        check(b["x"] == a["x"] - 100 and b["x"] + b["w"] == a["x"] + a["w"] and b["h"] == a["h"], f"left edge: {a} -> {b}")
        # no smaller than the app at 1x
        drag(b["x"] + b["w"] - 1, b["y"] + b["h"] - 1, b["x"] + 20, b["y"] + 20)
        c = win()
        check(c["w"] >= 320 and c["h"] >= 158 and c["w"] < 400, f"the smallest window: {c}")
        small = ctx.artifact("desktop-resize-small.png")
        g.hshot(small)
        # keys and the shell
        g.cmd("wm size 400 200")
        time.sleep(0.6)
        e = win()
        check((e["w"], e["h"]) == (804, 446), f"wm size: {e}")
        g.key("=", "alt")
        time.sleep(0.6)
        f = win()
        check(f["w"] == 868, f"Alt+=: {f}")
        g.key("-", "alt")
        time.sleep(0.6)
        check(win()["w"] == 804, f"Alt+-: {win()}")
        n = win()
        # maximise: the whole work area, the app at exactly 6x
        g.key("ENTER", "alt")
        time.sleep(1.0)
        x = win()
        check(x["max"] and (x["x"], x["y"], x["w"], x["h"], x["k"]) == (0, 0, 1920, 1024, 6), f"maximised: {x}")
        maxed = ctx.artifact("desktop-resize-max.png")
        g.hshot(maxed)
        # full screen from there and back: still maximised, then the old size
        g.key("ENTER", "alt+shift")
        time.sleep(1.0)
        x = win()
        check(x["full"] and (x["w"], x["h"], x["k"]) == (1920, 1080, 6), f"full screen: {x}")
        time.sleep(2.5)                                    # the toast goes
        full = ctx.artifact("desktop-resize-full.png")
        g.hshot(full)
        g.key("F11", "alt")
        time.sleep(1.0)
        check(win()["max"] and not win()["full"], f"Alt+F11 did not go back to maximised: {win()}")
        g.key("ENTER", "alt")
        time.sleep(1.0)
        x = win()
        check(all(x[q] == n[q] for q in ("x", "y", "w", "h", "k", "view")), f"restored: {n} -> {x}")
        # the Apps menu: up from the first row wraps to the last, "Full screen" is the third from below
        g.key("HOME")
        time.sleep(0.5)
        for _ in range(3):
            g.key("UP")
        time.sleep(0.3)
        g.key("ENTER")
        time.sleep(1.0)
        check(win()["full"], f"the menu's Full screen: {win()}")
        g.key("HOME")
        time.sleep(0.5)
        menu = ctx.artifact("desktop-resize-full-menu.png")
        g.hshot(menu)
        g.key("ESC")
        # another window in front: the task bar is back
        g.cmd("app files")
        time.sleep(1.2)
        front = ctx.artifact("desktop-resize-full-behind.png")
        g.hshot(front)
        g.cmd("app settings")
        time.sleep(0.6)
        g.key("ENTER", "alt+shift")
        time.sleep(1.0)
        # another scale: the same window in logical pixels
        m0 = g.mark()
        g.cmd("cfg set wm.scale 1")
        g.cmd("wm restart")
        check(g.wait(r"wm: desktop 1920x1080 \(scale 1\)", 8, start=m0), "no 1x desktop")
        time.sleep(1.0)
        r = win()
        check((r["w"], r["h"]) == (402, 220), f"the size at 1x: {r}")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    from czlib import read_png
    _, h, rows = read_png(full)
    mid = len(rows[0]) // 6 * 3
    check(all(v == 0 for v in rows[h - 4][:mid]), "the task bar shows in full screen")
    _, h, rows = read_png(front)
    check(any(v != 0 for v in rows[h - 4][:mid]), "no task bar with another window in front")
    return "corner, left edge, smallest, click in a shrunk app, Alt+=/-, wm size, max 6x, full screen by keys and menu"


def _reflow_boot(ctx, name, settings=()):
    ctx.require_symbols("wm_win_set_reflow", "cz_term_resize", what="terminals that follow the window size")
    if not ctx.czrun_has("--hdmi") or not ctx.czrun_has("--mouse"):
        raise Skip("czrun has no --hdmi / --mouse")
    return _boot_ui(ctx, name, sd=ctx.sd_image(name, settings=list(settings)), net=bool(settings),
                    extra={"hdmi": "1920x1080", "mouse": "tablet"})


def _reflow_grid(g, name):
    """what `stty` typed into the focused terminal says: (columns, rows)"""
    g.type(f"stty > /sd/{name}\n")
    time.sleep(1.0)
    out = g.cmd(f"cat /sd/{name}", expect=r"rows \d+ cols \d+")
    m = re.search(r"rows (\d+) cols (\d+)", out)
    check(m, f"stty: {out!r}")
    return int(m.group(2)), int(m.group(1))


def _reflow_cells(ctx, w, h):
    """The grid of a terminal of w x h pixels: 6x8 cells, or 7x16 in kernels with Japanese input (CZ_IME_SKK)."""
    return (w // 7, h // 16) if ctx.info.has("cz_term_create_text") else (w // 6, h // 8)


def _reflow_shot(ctx, g, name, lcd=False):
    path = ctx.artifact(f"desktop-reflow-{name}.png")
    (g.shot if lcd else g.hshot)(path)
    return path


@test("desktop-reflow", "ui")
def ui_desktop_reflow(ctx):
    """A Terminal window on the HDMI desktop gets more columns and rows when it grows (text of the same
    size), wrapped lines and the scrollback are kept, the LCD shows the part around the cursor, unplugging goes back to 53 columns, term.reflow=0 enlarges the text instead
    (desktop-reflow-*.png)."""
    g = _reflow_boot(ctx, "ui-desktop-reflow")

    def win(app):
        return _windows(g)[2][app]

    lcd = _reflow_cells(ctx, 320, 170 - 12)                # below the status bar
    try:
        g.cmd("app terminal")
        time.sleep(1.2)
        got = _reflow_grid(g, "g0")
        check(got == lcd, f"a new Terminal window is {got}, not {lcd}")
        g.type("ls -l /sd/system\n")
        time.sleep(0.8)
        g.type("echo " + "0123456789" * 9 + "\n")
        time.sleep(0.8)
        _reflow_shot(ctx, g, "before")
        # drag the corner by +400, +300: the picture stays, then 33 columns and 18 rows more
        w = win("terminal")
        x, y = w["x"] + w["w"] - 1, w["y"] + w["h"] - 1
        g.mouse(f"at {x} {y}")
        time.sleep(0.2)
        g.mouse("down left")
        g.mouse(f"at {x + 200} {y + 150}")
        g.mouse(f"at {x + 400} {y + 300}")
        time.sleep(0.5)
        _reflow_shot(ctx, g, "during")
        g.mouse("up left")
        time.sleep(1.0)
        w = win("terminal")
        check(w["k"] == 2 and w["view"] is None and abs(w["app"][0] - 520) <= 1, f"after the drag: {w}")
        _reflow_shot(ctx, g, "corner")
        got = _reflow_grid(g, "g1")
        check(got == _reflow_cells(ctx, w["app"][0], w["app"][1] - 12) and w["app"][0] >= 519, f"{got} in {w}")
        # maximised, full screen
        g.key("ENTER", "alt")
        time.sleep(1.2)
        full = _reflow_cells(ctx, 960, 61 * 8)
        check(_reflow_grid(g, "g2") == full, f"maximised, not {full}: {win('terminal')}")
        g.type("ps\n")
        time.sleep(1.0)
        _reflow_shot(ctx, g, "max")
        _reflow_shot(ctx, g, "max-lcd", lcd=True)
        g.type("echo " + "abcdefghij" * 12)                # the cursor beyond the LCD's 53 columns
        time.sleep(0.8)
        _reflow_shot(ctx, g, "max-lcd-right", lcd=True)
        g.type("\n")
        g.key("ENTER", "alt+shift")
        time.sleep(1.2)
        check(_reflow_grid(g, "g3") == _reflow_cells(ctx, 960, 540), f"full screen: {win('terminal')}")
        g.key("ENTER", "alt+shift")
        time.sleep(1.0)
        # smaller than the LCD's grid at 2x: smaller text, never fewer columns
        g.key("ENTER", "alt")
        time.sleep(0.8)
        g.cmd("wm size 200 150")
        time.sleep(1.0)
        w = win("terminal")
        check(w["app"][0] >= 320 and w["app"][1] >= 170, f"small: {w}")
        got = _reflow_grid(g, "g4")
        check(got[0] >= lcd[0] and got[1] >= lcd[1], f"small: {got}")
        _reflow_shot(ctx, g, "small")
        # unplugged: the Terminal is on the LCD with the grid it began with
        g.cmd("app terminal")
        time.sleep(0.8)
        g.key("ENTER", "alt")
        time.sleep(1.0)
        m0 = g.mark()
        g.hdmi_plug(False)
        check(g.wait(r"wm: desktop stopped", 5, start=m0), "unplugging did not stop the desktop")
        time.sleep(1.0)
        check(_reflow_grid(g, "g5") == lcd, f"on the LCD it should be {lcd} again")
        _reflow_shot(ctx, g, "unplugged-lcd", lcd=True)
        m0 = g.mark()
        g.hdmi_plug(True)
        check(g.wait(r"wm: desktop \d+x\d+", 5, start=m0), "plugging in again did not start the desktop")
        time.sleep(1.0)
        g.key("ENTER", "alt")
        time.sleep(1.2)
        check(_reflow_grid(g, "g6") == full, "maximised after plugging in again")
        # the old way
        g.type("exit\n")
        time.sleep(1.0)
        g.cmd("cfg set term.reflow 0")
        g.cmd("app terminal")
        time.sleep(1.0)
        g.key("ENTER", "alt")
        time.sleep(1.2)
        w = win("terminal")
        check(w["k"] == 6 and _reflow_grid(g, "g7") == lcd, f"term.reflow=0: {w}")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return "{}x{} -> corner -> {}x{} (max) -> full screen; unplug / replug; term.reflow=0".format(*lcd, *full)


@test("desktop-reflow-ssh", "ui")
def ui_desktop_reflow_ssh(ctx):
    """The SSH app on the HDMI desktop: the session's grid follows the window and the host learns it; the
    host list is 320x170 again afterwards (desktop-reflow-ssh*.png)."""
    g = _reflow_boot(ctx, "ui-desktop-reflow-ssh", [
        "ssh.enabled=1", "ssh.password=cardputer", "ssh.client.0.host=127.0.0.1", "ssh.client.0.user=tester"])
    try:
        # the SSH app: the saved host (this machine)
        g.cmd("app ssh")
        time.sleep(1.0)
        g.key("DOWN")
        g.key("ENTER")
        time.sleep(0.6)
        g.key("ENTER")                                     # Connect
        time.sleep(4.0)
        _reflow_shot(ctx, g, "ssh-hostkey")
        g.key("ENTER")                                     # trust the host key
        time.sleep(3.0)
        g.type("cardputer\n")
        time.sleep(4.0)
        first, larger = _reflow_cells(ctx, 320, 170), _reflow_cells(ctx, 700, 400)
        check(_reflow_grid(g, "s0") == first, f"SSH: {_windows(g)[2]['ssh']}")
        g.cmd("wm size 700 400")
        time.sleep(1.5)
        check(_reflow_grid(g, "s1") == larger, f"SSH at 700x400: {_windows(g)[2]['ssh']}")
        _reflow_shot(ctx, g, "ssh")
        g.type("exit\n")
        time.sleep(3.0)
        w = _windows(g)[2]["ssh"]
        check(w["app"] == (320, 170), f"the host list should be 320x170 again: {w}")
        _reflow_shot(ctx, g, "ssh-list")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return "the host saw {}x{} -> {}x{}; list 320x170".format(*first, *larger)


@test("desktop-reflow-dialog", "ui")
def ui_desktop_reflow_dialog(ctx):
    """A dialog (pasting two lines) in a large Terminal window: in the middle, on the LCD too, also when the
    window is resized under it; the terminal then fills the new size.  `edit` and the line editor follow a
    resize (desktop-reflow-dialog*.png, -edit*.png)."""
    g = _reflow_boot(ctx, "ui-desktop-reflow-dialog")
    try:
        g.cmd("echo one > /sd/two.txt")
        g.cmd("echo two >> /sd/two.txt")
        g.cmd("clip < /sd/two.txt")
        g.cmd("app terminal")
        time.sleep(1.0)
        g.cmd("wm size 700 400")
        time.sleep(0.8)
        g.key("v", "ctrl+shift")
        time.sleep(0.8)
        _reflow_shot(ctx, g, "dialog")
        _reflow_shot(ctx, g, "dialog-lcd", lcd=True)
        g.cmd("wm size 850 450")
        time.sleep(0.8)
        _reflow_shot(ctx, g, "dialog-larger")
        g.key("ESC")
        time.sleep(0.8)
        _reflow_shot(ctx, g, "dialog-closed")
        check(_reflow_grid(g, "d0") == _reflow_cells(ctx, 850, 450), f"after the dialog: {_windows(g)[2]['terminal']}")
        # typed in a wide window, then narrower: the line editor scrolls within the new width
        g.type("echo " + "abcdefghij" * 9)
        time.sleep(0.5)
        g.cmd("wm size 330 200")
        time.sleep(0.8)
        g.type("k")
        time.sleep(0.6)
        _reflow_shot(ctx, g, "line-narrow")
        g.key("c", "ctrl")
        time.sleep(0.4)
        g.type("edit /sd/two.txt\n")
        time.sleep(1.0)
        g.cmd("wm size 600 300")
        time.sleep(0.8)
        g.key("DOWN")
        time.sleep(0.8)
        _reflow_shot(ctx, g, "edit")
        g.key("q", "ctrl")
        time.sleep(0.8)
        check(_reflow_grid(g, "d1") == _reflow_cells(ctx, 600, 300), f"after edit: {_windows(g)[2]['terminal']}")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return "dialog at 700x400, resized to 850x450 under it; line editor and edit follow"


@test("keyboard", "ui")
def ui_keyboard(ctx):
    """USB keyboard (QEMU usb-kbd, czrun --usbkbd): the HID driver binds it with its LEDs; key
    events carry src=1 (`kbd log`); Shift, Ctrl, Caps Lock, key repeat; a letter jumps in the
    launcher (F stays F); the Windows key alone is HOME (not when it wakes the screen); Home
    reaches the Terminal; the JIS
    layout (auto on the Ro key, input.ext_layout); unplugging releases held keys
    (keyboard-*.png)."""
    ctx.require_symbols("cz_keyboard_hid_usage", "usbh_hid_parse_keys", what="USB keyboards")
    if not ctx.czrun_has("--usbkbd"):
        raise Skip("czrun has no --usbkbd")
    # behind a hub, like the Cardputer's USB-A port (and QEMU's DWC2 cannot lose its root device)
    g = _boot_ui(ctx, "ui-keyboard", sd=ctx.sd_image("ui-keyboard"), net=False,
                 extra={"usbkbd": "1.1", "qemu_arg": ["-device", "usb-hub,id=hub0,port=1"]})
    key_rx = r"kbd: key code={} action={} mods=0x{:02x} ch={} src=1"

    def ev(code, action, mods, ch, start):
        return re.search(key_rx.format(code, action, mods, ch), g.since(start))

    try:
        check(re.search(r"usb-hid: usb \d+: .*Keyboard: keyboard, report protocol, LEDs", g.log),
              "the HID driver did not bind QEMU's keyboard")
        g.cmd("kbd log on")
        # letters, Shift, symbols, Ctrl
        m = g.mark()
        g.usbkey("aZ!", verb="usbtype")
        g.usbkey("c+ctrl")
        time.sleep(0.6)
        check(ev(30, 1, 0, 97, m), "a: " + repr(g.since(m)[-300:]))
        check(ev(44, 1, 1, 90, m) and ev(2, 1, 1, 33, m), "Z / ! with Shift")
        check(ev(46, 1, 2, 99, m), "Ctrl+C: ch is the letter")
        # Caps Lock: letters only; the lock shows in `kbd` and goes to the keyboard's LEDs
        m = g.mark()
        g.usbkey("caps_lock")
        g.usbkey("b1", verb="usbtype")
        time.sleep(0.5)
        check(ev(48, 1, 0x20, 66, m) and ev(2, 1, 0x20, 49, m), "Caps Lock: " + repr(g.since(m)[-300:]))
        out = g.cmd("kbd")
        check(re.search(r"external: 1 keyboard, US layout \(auto\).*locks: num caps", out), f"kbd: {out!r}")
        out = g.cmd("hid")
        check(re.search(r"keyboard .*report.*LEDs$", out, re.M) and "failed" not in out, f"hid: {out!r}")
        g.usbkey("caps_lock")
        # key repeat (400 ms, then every 60 ms)
        m = g.mark()
        g.usbkey("x", verb="usbkey_down")
        time.sleep(0.9)
        g.usbkey("x", verb="usbkey_up")
        time.sleep(0.3)
        reps = len(re.findall(r"kbd: key code=45 action=2 ", g.since(m)))
        check(3 <= reps <= 12 and ev(45, 0, 0, 0, m), f"repeat: {reps} repeats")
        # launcher: F is a letter (jumps to Files), not Up
        g.cmd("app launcher")
        time.sleep(0.8)
        m = g.mark()
        g.usbkey("f")
        time.sleep(0.4)
        shot = ctx.artifact("keyboard-launcher-f.png")
        g.shot(shot)
        g.usbkey("ret")
        check(g.wait(r"ui: app files started", 4, start=m), "F + Enter did not open Files")
        # the Windows key alone: HOME; a tap that wakes the screen does only that
        time.sleep(0.8)
        out = g.cmd("power sleep")
        check("state sleep" in out, f"power sleep: {out!r}")
        m = g.mark()
        g.usbkey("meta_l")
        time.sleep(1.0)
        out = g.cmd("power")
        check(re.search(r"state +(active|dim)", out), f"the Windows key did not wake the screen: {out!r}")
        check(not re.search(r"app launcher started", g.since(m)), "the waking tap went HOME")
        m = g.mark()
        g.usbkey("meta_l")
        check(g.wait(r"ui: app launcher started", 4, start=m), "the Windows key did not go HOME")
        check(ev(125, 1, 0x08, 0, m) and ev(125, 0, 0, 0, m), "Windows key events (Fn while held)")
        # Terminal: Home edits the line (the app stays in front)
        g.cmd("app terminal")
        time.sleep(1.2)
        m = g.mark()
        g.usbkey("cho keyboard ok", verb="usbtype")
        g.usbkey("home")
        g.usbkey("e")
        time.sleep(0.3)
        g.usbkey("ret")
        time.sleep(0.8)
        check(not re.search(r"app launcher started", g.since(m)), "Home left the Terminal")
        term = ctx.artifact("keyboard-terminal.png")
        g.shot(term)
        # JIS: auto switches on a JIS-only key; the setting forces a layout
        m = g.mark()
        g.usbkey("2+shift")
        g.usbkey("ro")
        g.usbkey("2+shift")
        g.usbkey("bracket_left")
        time.sleep(0.5)
        check(ev(3, 1, 1, 64, m), "US: Shift+2 is @")
        check(re.search(r"external keyboard layout: Japanese", g.since(m)), "auto did not pick JIS on Ro")
        check(ev(89, 1, 0, 92, m) and ev(3, 1, 1, 34, m) and ev(26, 1, 0, 64, m),
              "JIS: Ro is \\, Shift+2 is \", [ is @: " + repr(g.since(m)[-400:]))
        g.cmd("cfg set input.ext_layout 1")
        time.sleep(2.2)                          # the keyboard re-reads its settings every 2 s
        m = g.mark()
        g.usbkey("2+shift")
        time.sleep(0.4)
        check(ev(3, 1, 1, 64, m), "input.ext_layout=1: Shift+2 is @ again")
        g.cmd("cfg set input.ext_layout 0")
        # Settings > Keyboard shows the layout row
        g.cmd("app settings")
        time.sleep(1.0)
        g.usbkey("k")                            # a letter jumps to Keyboard
        time.sleep(0.3)
        g.usbkey("ret")
        time.sleep(0.8)
        for name in ("down",) * 4:
            g.usbkey(name)
        time.sleep(0.5)
        g.shot(ctx.artifact("keyboard-settings.png"))
        # gone with a key held (host mode off: the driver's unplug path; QEMU's DWC2 cannot
        # lose a device with a transfer queued): the key is released; back with `usbhost start`
        g.cmd("app launcher")
        time.sleep(0.6)
        m = g.mark()
        g.usbkey("y", verb="usbkey_down")
        time.sleep(0.2)
        g.cmd("usbhost stop", timeout=8, expect=r"host mode off")
        check(g.wait(r"usb-hid: usb \d+: keyboard removed", 5, start=m), "no removal")
        time.sleep(0.3)
        check(ev(21, 0, 0, 0, m), "the held key was not released")
        out = g.cmd("kbd")
        check("external: 0 keyboards" in out, f"kbd after unplug: {out!r}")
        g.usbkey("y", verb="usbkey_up")
        m = g.mark()
        g.cmd("usbhost start", timeout=8)
        check(g.wait(r"usb-hid: usb \d+: .*Keyboard: keyboard", 8, start=m), "not back after usbhost start")
        time.sleep(0.5)
        m = g.mark()
        g.usbkey("q")
        time.sleep(0.4)
        check(ev(16, 1, 0, 113, m), "typing after re-attach")
        check(not g.faulted(), "guest fault")
        return (f"LEDs, Shift/Ctrl/Caps, {reps} repeats, F jumps in the launcher, Windows = HOME (not on wake), Home in "
                "Terminal, JIS auto + forced, keys released on stop, back after start")
    finally:
        g.stop()


@test("mouse-lcd", "ui")
def ui_mouse_lcd(ctx):
    """USB mouse behind a hub (like the Cardputer's USB-A port), no HDMI: the cursor on the LCD,
    the wheel moves the Settings selection, a click opens a row, the launcher turns on a click
    (mouse-lcd-*.png)."""
    ctx.require_symbols("cz_pointer_report", "ui_overlay_cursor", what="mouse on the LCD")
    if not ctx.czrun_has("--mouse"):
        raise Skip("czrun has no --mouse")
    g = _boot_ui(ctx, "ui-mouse-lcd", sd=ctx.sd_image("ui-mouse-lcd"), net=False,
                 extra={"mouse": "rel@1.2", "qemu_arg": ["-device", "usb-hub,id=hub0,port=1"]})
    try:
        check(re.search(r"usb-hid: usb \d+: .*mouse, report protocol, wheel \(full speed", g.log),
              "the HID driver did not bind the mouse behind the hub")
        home = ctx.artifact("mouse-lcd-home.png")
        g.shot(home)
        g.mouse("move 50 30")
        time.sleep(0.5)
        st = g.cmd("mouse", expect=r"cursor:")
        check(re.search(r"cursor: LCD \d+,\d+ \(shown\)", st), f"no LCD cursor: {st!r}")
        cur = ctx.artifact("mouse-lcd-cursor.png")
        g.shot(cur)
        check(0 < image_diff(home, cur) < 0.02, "the cursor did not appear (or the screen changed)")
        m0 = g.mark()
        g.cmd("app settings")
        check(g.wait(r"ui: app settings started", 4, start=m0), "settings did not start")
        time.sleep(1.0)
        top = ctx.artifact("mouse-lcd-settings.png")
        g.shot(top)
        g.mouse("wheel -2")
        time.sleep(0.6)
        wheel = ctx.artifact("mouse-lcd-wheel.png")
        g.shot(wheel)
        check(image_diff(top, wheel) > 0.01, "the wheel did not move the selection")
        # the cursor stops in the top-left corner; 35 counts down (accelerated, a third of
        # the desktop speed: ~21 px however QEMU splits them) is the first row, Display
        g.mouse("move -2000 -2000")
        time.sleep(0.3)
        st = g.cmd("mouse", expect=r"cursor:")
        check("cursor: LCD 0,0" in st, f"the cursor did not stop at the corner: {st!r}")
        g.mouse("move 40 35")
        time.sleep(0.3)
        st = g.cmd("mouse", expect=r"cursor:")
        y = int(re.search(r"cursor: LCD \d+,(\d+)", st).group(1))
        check(13 <= y < 31, f"the cursor is not on the first row: {st!r}")
        g.mouse("click")
        time.sleep(1.0)
        page = ctx.artifact("mouse-lcd-page.png")
        g.shot(page)
        check(image_diff(wheel, page) > 0.05, f"the click did not open a page ({st.strip()})")
        g.mouse("click right")
        time.sleep(0.8)
        back = ctx.artifact("mouse-lcd-back.png")
        g.shot(back)
        check(image_diff(page, back) > 0.05, "right click did not go back")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return "LCD cursor, wheel, row click, right click back (mouse behind a hub)"
