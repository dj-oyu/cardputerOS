"""Motion sensor (IMU) and camera: shell commands, the Level and Camera apps, and the Cardputer Zero
Lite, which has neither (czrun --lite).  The emulator side is tools/emu/czsensors.py."""
import re
import time

from czlib import test, check, Skip, Fail, image_stats, image_diff


def _sensors(g):
    s = getattr(g.emu, "sensors", None)
    if s is None:
        raise Skip("czrun has no simulated sensors (tools/emu/czsensors.py)")
    return s


def _floats(text, label):
    m = re.search(label + r"\s+x\s+([-+\d.]+)\s+y\s+([-+\d.]+)\s+z\s+([-+\d.]+)", text)
    if not m:
        raise Fail(f"no '{label}' line in: {text[-400:]!r}")
    return tuple(float(v) for v in m.groups())


def _near(a, b, tol):
    return all(abs(x - y) <= tol for x, y in zip(a, b))


@test("imu_read", "imu")
def imu_read(ctx):
    """`imu` finds the emulated IMU + magnetometer; `imu read` follows the simulated orientation
    (accelerometer, tilt, tilt-compensated heading)."""
    ctx.require_symbols("cz_imu_present", "cz_imu_read", what="IMU driver")
    with ctx.guest("imu-read", sd=ctx.sd_image("imu")) as g:
        sensors = _sensors(g)
        g.boot(15)
        info = g.cmd("imu")
        check("pv" in info and re.search(r"^mag\s+\S", info, re.M), f"imu info: {info!r}")
        flat = g.cmd("imu read", expect=r"tilt")
        a = _floats(flat, "accel")
        m = _floats(flat, "mag")
        check(_near(a, (0, 0, 1), 0.01), f"flat accel {a}")
        check(_near(m, (0, 30, -35), 0.2), f"flat field {m}")
        hd = re.search(r"heading (\d+)", flat)
        check(hd and int(hd.group(1)) in (0, 359, 360), f"flat heading: {flat!r}")
        sensors.set_tilt(20, -10, 90)
        time.sleep(0.1)
        tilted = g.cmd("imu read", expect=r"tilt")
        pr = re.search(r"pitch ([-+\d.]+)\s+roll ([-+\d.]+)", tilted)
        hd = re.search(r"heading (\d+)", tilted)
        check(pr and abs(float(pr.group(1)) - 20) < 0.3, f"pitch: {tilted!r}")
        check(pr and abs(float(pr.group(2)) + 9.4) < 0.3, f"roll: {tilted!r}")
        check(hd and abs(int(hd.group(1)) - 90) <= 1, f"heading: {tilted!r}")
        state = g.cmd("imu")
        check(re.search(r"0 users", state) is not None, f"imu left open after read: {state!r}")
        check(not g.faulted(), f"fault: {g.faulted()}")
    return f"flat a={a} m={m}; pitch 20 roll -10 heading 90 -> pitch {pr.group(1)} roll {pr.group(2)} heading {hd.group(1)}"


@test("camera_stream", "camera")
def camera_stream(ctx):
    """`camera stream` converts frames at the requested rate, auto exposure and white balance settle;
    `camera snap` writes a BMP; the camera is off again afterwards."""
    ctx.require_symbols("cz_camera_present", "cz_camera_open", what="camera driver")
    with ctx.guest("camera-stream", sd=ctx.sd_image("camera")) as g:
        _sensors(g)
        g.boot(15)
        info = g.cmd("camera")
        check("pv" in info and "640x480" in info, f"camera info: {info!r}")
        out = g.cmd("camera stream 45", timeout=15, expect=r"fps\), mean brightness \d+")
        m = re.search(r"(\d+) frames (\d+)x(\d+) in (\d+) ms \((\d+)\.(\d) fps\), mean brightness (\d+)", out)
        check(m, f"stream output: {out!r}")
        fps = int(m.group(5)) + int(m.group(6)) / 10
        bright = int(m.group(7))
        info = g.cmd("camera")
        wb = re.search(r"white balance r ([\d.]+) b ([\d.]+)", info)
        check(wb, f"no white balance in: {info!r}")
        r, b = float(wb.group(1)), float(wb.group(2))
        check("state     off" in info, f"camera still streaming after the command: {info!r}")
        check(10 <= fps <= 17, f"frame rate {fps} (15 requested)")
        check(70 <= bright <= 170, f"mean brightness {bright} (auto exposure)")
        # the emulator's sensor sees red 0.55 / blue 0.7: grey world on its grey patches
        check(1.6 <= r <= 2.0 and 1.3 <= b <= 1.6, f"white balance r {r} b {b}")
        snap = g.cmd("camera snap /sd/snap.bmp 640x480", timeout=10, expect=r"snap\.bmp: \d+x\d+")
        check("640x480" in snap, f"snap: {snap!r}")
        st = g.cmd("stat /sd/snap.bmp")
        size = re.search(r"(\d{6,})", st)
        check(size and int(size.group(1)) == 54 + 640 * 480 * 3, f"BMP size: {st!r}")
        check(not g.faulted(), f"fault: {g.faulted()}")
    return f"{fps} fps, brightness {bright}, white balance r {r} b {b}, 640x480 BMP {size.group(1)} bytes"


V_KEY = (3, 5)                                # keyboard matrix position of V


def _hold(g, pos, secs):
    """Press a matrix key and keep it down for secs (key repeat starts after 400 ms)."""
    g.emu.push_event(1, 1, row=pos[0], col=pos[1])
    time.sleep(secs)


def _release(g, pos):
    g.emu.push_event(1, 0, row=pos[0], col=pos[1])
    time.sleep(0.3)


@test("camera_app", "camera")
def camera_app(ctx):
    """Camera app: viewfinder (camera-viewfinder.png), G + Tab show the grid and the next photo size
    (camera-grid.png). V held with no photos keeps the camera running (camera-nophotos.png). Enter
    saves /sd/DCIM/IMG_0001.bmp at the full size again; V held opens it once, without the key
    repeat toggling back (camera-viewer.png). Esc releases the camera."""
    ctx.require_symbols("cz_camera_open", "cz_app_launch", what="camera app")
    with ctx.guest("camera-app", sd=ctx.sd_image("camera-app")) as g:
        sensors = _sensors(g)
        g.boot(15)
        g.wait_quiet(1.0, 6)
        g.serial("app camera\n")
        check(g.wait(r"ui: app camera started", 4), "camera app did not start")
        time.sleep(2.5)
        vf = ctx.artifact("camera-viewfinder.png")
        g.shot(vf)
        sensors.light = 0.15                  # darker scene: auto exposure lengthens the exposure
        time.sleep(2.0)
        vf2 = ctx.artifact("camera-dark.png")
        g.shot(vf2)
        sensors.light = 1.0
        time.sleep(2.5)                       # auto exposure back to daylight
        g.key("g")                            # grid on
        g.key("TAB")                          # photo size: half
        time.sleep(1.0)
        grid = ctx.artifact("camera-grid.png")
        g.shot(grid)
        g.key("TAB")
        g.key("TAB")                          # back to the full size
        g.key("g")
        time.sleep(0.5)
        mn = g.mark()
        _hold(g, V_KEY, 1.0)                  # no photos yet: a note, the camera keeps running
        nophotos = ctx.artifact("camera-nophotos.png")
        g.shot(nophotos)
        _release(g, V_KEY)
        nophotos_log = g.since(mn)
        m0 = g.mark()
        g.key("ENTER")
        saved = g.wait(r"camera: photo (\S+) \((\d+)x(\d+)\)", 6, start=m0)
        time.sleep(1.0)
        shot = ctx.artifact("camera-saved.png")
        g.shot(shot)
        mv = g.mark()
        _hold(g, V_KEY, 1.5)                  # key repeat must not toggle the viewer
        viewer = ctx.artifact("camera-viewer.png")
        g.shot(viewer)
        _release(g, V_KEY)
        viewer_log = g.since(mv)
        g.key("ESC")
        time.sleep(0.5)
        m1 = g.mark()
        g.key("ESC")
        closed = g.wait(r"camera: closed", 4, start=m1)
        time.sleep(0.5)
        check(not g.faulted(), f"fault: {g.faulted()}")
    colours, nonbg = image_stats(vf)
    check(colours > 50, f"viewfinder looks empty ({colours} colours)")
    check(saved, "no photo saved after Enter")
    check(saved.group(1) == "/sd/DCIM/IMG_0001.bmp", f"photo path {saved.group(1)}")
    check((saved.group(2), saved.group(3)) == ("640", "480"), f"photo size {saved.group(2)}x{saved.group(3)}")
    check("camera: closed" not in nophotos_log, "V with no photos stopped the camera")
    check(viewer_log.count("camera: closed") == 1,
          f"V held: the camera closed {viewer_log.count('camera: closed')} times (key repeat toggles the viewer)")
    check(image_diff(vf, viewer) > 0.05, "viewer screen looks like the viewfinder")
    check(closed, "the camera stayed open after Esc")
    return f"viewfinder {colours} colours; saved {saved.group(1)} {saved.group(2)}x{saved.group(3)}"


@test("level_app", "imu")
def level_app(ctx):
    """Level app: the bubble follows the tilt (level-tilted.png vs level-flat.png), the compass
    turns with the heading (level-compass.png), Enter in the compass view calibrates while the
    device turns (level-calibrate.png; the simulated field has no offset), Data shows the raw
    values (level-data.png)."""
    ctx.require_symbols("cz_imu_open", "cz_app_launch", what="level app")
    with ctx.guest("level-app", sd=ctx.sd_image("level-app")) as g:
        sensors = _sensors(g)
        g.boot(15)
        g.wait_quiet(1.0, 6)
        g.serial("app level\n")
        check(g.wait(r"ui: app level started", 4), "level app did not start")
        sensors.set_tilt(0.2, 0.3, 0)
        time.sleep(1.0)
        flat = ctx.artifact("level-flat.png")
        g.shot(flat)
        sensors.set_tilt(10, -6, 0)
        time.sleep(1.0)
        tilted = ctx.artifact("level-tilted.png")
        g.shot(tilted)
        g.key("TAB")
        sensors.set_tilt(0, 0, 45)
        time.sleep(1.0)
        comp1 = ctx.artifact("level-compass.png")
        g.shot(comp1)
        sensors.set_tilt(0, 0, 200)
        time.sleep(1.0)
        comp2 = ctx.artifact("level-compass-200.png")
        g.shot(comp2)
        mc = g.mark()
        g.key("ENTER")                    # not C: that is the right arrow here
        time.sleep(0.6)
        cal = ctx.artifact("level-calibrate.png")
        g.shot(cal)
        for p, r, h in ((0, 0, 0), (0, 0, 90), (0, 0, 180), (0, 0, 270), (80, 0, 0), (-80, 0, 0),
                        (0, 80, 0), (0, -80, 0), (0, 180, 0), (0, 180, 90), (0, 180, 180), (0, 180, 270)):
            sensors.set_tilt(p, r, h)
            time.sleep(0.35)
        mo = g.wait(r"compass offset ([-\d.]+),([-\d.]+),([-\d.]+) uT saved", 20, start=mc)
        check(mo, "compass calibration did not finish")
        off = [float(v) for v in mo.groups()]
        check(max(abs(v) for v in off) < 3, f"compass offset {off} uT, expected about 0 (no offset in the model)")
        sensors.set_tilt(0, 0, 200)
        time.sleep(2.5)                   # toast
        g.key("TAB")
        time.sleep(1.5)
        data = ctx.artifact("level-data.png")
        g.shot(data)
        m0 = g.mark()
        g.key("ESC")
        g.wait(r"ui: app level exited", 3, start=m0)
        time.sleep(0.3)
        state = g.cmd("imu")
        check(not g.faulted(), f"fault: {g.faulted()}")
    moved = image_diff(flat, tilted)
    turned = image_diff(comp1, comp2)
    check(moved > 0.01, f"the bubble did not move ({moved:.1%} of the screen changed)")
    check(turned > 0.003, f"the compass did not turn ({turned:.1%} changed)")
    check(re.search(r"0 users", state) is not None, f"IMU still open after Esc: {state!r}")
    return (f"tilt changed {moved:.1%} of the screen, heading 45 -> 200 changed {turned:.1%}, "
            f"calibrated offset {off[0]:+.1f} {off[1]:+.1f} {off[2]:+.1f} uT")


@test("lite", "imu")
def lite_model(ctx):
    """Cardputer Zero Lite (czrun --lite): no IMU, no camera.  The commands say so and fail, the
    launcher hides Camera and Level, `app camera` / `app level` show a notice (lite-camera.png)."""
    if not ctx.czrun_has("--lite"):
        raise Skip("czrun has no --lite")
    ctx.require_symbols("cz_imu_present", "cz_camera_present", what="IMU / camera drivers")
    with ctx.guest("lite", sd=ctx.sd_image("lite"), extra={"lite": True}) as g:
        g.boot(15)
        log = g.log
        imu = g.cmd("imu; echo status=$?")
        cam = g.cmd("camera snap; echo status=$?")
        apps = g.cmd("app list")
        g.wait_quiet(0.5, 4)
        launcher = ctx.artifact("lite-launcher.png")
        g.shot(launcher)
        g.serial("app camera\n")
        g.wait(r"ui: app camera started", 4)
        time.sleep(1.0)
        cam_shot = ctx.artifact("lite-camera.png")
        g.shot(cam_shot)
        g.key("ESC")
        time.sleep(0.8)
        g.serial("app level\n")
        g.wait(r"ui: app level started", 4)
        time.sleep(1.0)
        lvl_shot = ctx.artifact("lite-level.png")
        g.shot(lvl_shot)
        g.key("ESC")
        time.sleep(0.5)
        check(not g.faulted(), f"fault: {g.faulted()}")
    check("no IMU on this device" in imu and "status=1" in imu, f"imu: {imu!r}")
    check("no camera on this device" in cam and "status=1" in cam, f"camera: {cam!r}")
    check(re.search(r"camera\s+Camera \(no hardware\)", apps) and re.search(r"level\s+Level \(no hardware\)", apps),
          f"app list: {apps!r}")
    check("emulator has no camera" in log and "emulator has no IMU" in log, "boot log lacks the Lite notices")
    check(image_stats(cam_shot)[1] > 0.01, "lite-camera.png is blank")
    return "imu/camera report no hardware (status 1), apps listed as (no hardware), notice screens drawn"
