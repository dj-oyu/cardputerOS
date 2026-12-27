"""Simulated IMU and camera for tools/emu/czrun.py (PV devices of include/cz/pv.h).

The emulated Cardputer Zero has a BMI270 + BMM150 style IMU and an IMX219
style camera; the Lite model (czrun --lite) has neither: the host leaves
CZPV_F_IMU / CZPV_F_CAMERA clear and the guest finds no device.

IMU: device axes (x right, y towards the top edge of the screen, z out of the
keyboard).  The orientation is set by heading / pitch / roll; the
accelerometer reads "up" (flat: 0, 0, +1 g), the magnetometer a field of
30 uT north + 35 uT down (Japan-like inclination).

Camera: a synthetic scene (sky, sun, hills, a house, six colour patches),
rendered once as a linear RAW8 RGGB mosaic with a green-heavy sensor response
(so white balance has work to do), then for every frame scaled by
exposure_us * gain / (10 ms * 1x) and the scene light level, plus the black
level 16.  The same scene is drawn by emu/core/sensors.c (GUI emulator).

Script commands (czrun):
  imu tilt <pitch> <roll> [heading]   orientation in degrees (default flat, north)
  imu accel <x> <y> <z>               raw accelerometer in g (overrides tilt)
  imu gyro <x> <y> <z>                rotation rate in deg/s
  imu nomag                           no magnetometer (BMI270 without BMM150)
  camera light <factor>               scene brightness (1 = daylight scene, 0.05 = dim room)
"""
import math
import struct

F_IMU, F_CAMERA = 1 << 10, 1 << 11
OFF_IMU, OFF_CAMERA, OFF_CAM_BUF = 0xA000, 0xB000, 0x300000
CAM_BUFS, CAM_BUF_BYTES = 3, 0x50000
CAM_W, CAM_H = 640, 480
CAM_NONE = 0xFFFFFFFF
BLACK = 16
# sensor response: raw = light * (R, G, B) gain; green is the most sensitive
RESPONSE = (0.55, 1.0, 0.7)
FIELD_NT = (0.0, 30000.0, -35000.0)    # world: east, north, up


def scene_rgb(x, y, w, h):
    """Linear scene radiance 0..~1.2 at pixel (x, y) (shared with emu/core/sensors.c)."""
    u, v = x / w, y / h
    horizon = 0.56 + 0.04 * math.sin(u * 9.0) + 0.02 * math.sin(u * 23.0 + 1.0)
    # colour patches along the bottom
    if 0.82 <= v <= 0.95 and 0.05 <= u <= 0.95:
        i = int((u - 0.05) / 0.15)
        if (u - 0.05) - i * 0.15 < 0.13:
            return ((0.60, 0.06, 0.05), (0.08, 0.40, 0.10), (0.05, 0.08, 0.45),
                    (0.75, 0.62, 0.05), (0.85, 0.85, 0.85), (0.18, 0.18, 0.18))[min(i, 5)]
        return (0.02, 0.02, 0.02)
    # house: wall, door, window, roof
    if 0.14 <= u <= 0.36 and 0.42 <= v <= 0.70:
        if 0.22 <= u <= 0.28 and v >= 0.56:
            return (0.20, 0.10, 0.05)
        if 0.29 <= u <= 0.34 and 0.47 <= v <= 0.54:
            return (0.35, 0.55, 0.70)
        return (0.70, 0.62, 0.45)
    if 0.11 <= u <= 0.39 and 0.30 <= v < 0.42 and abs(u - 0.25) <= (v - 0.30) / 0.12 * 0.14:
        return (0.55, 0.10, 0.06)
    if v >= horizon:
        d = (v - horizon) / (1.0 - horizon)
        stripe = 0.04 if int(u * 24 + d * 6) % 2 else 0.0
        return (0.10 + stripe, 0.32 - 0.12 * d + stripe, 0.07)
    # sun
    dx, dy = (u - 0.78) * w / h, v - 0.18
    r2 = dx * dx + dy * dy
    if r2 < 0.07 * 0.07:
        return (1.20, 1.10, 0.80)
    glow = max(0.0, 0.25 - r2 * 6.0)
    t = v / 0.6
    return (0.22 + 0.25 * t + glow, 0.40 + 0.25 * t + glow, 0.80 + 0.10 * t + glow * 0.6)


def render_base(w=CAM_W, h=CAM_H):
    """Linear RAW8 RGGB mosaic of the scene (no black level): bytes of w*h."""
    out = bytearray(w * h)
    for y in range(h):
        row = y * w
        for x in range(w):
            r, g, b = scene_rgb(x, y, w, h)
            if y & 1 == 0:
                c = r * RESPONSE[0] if x & 1 == 0 else g * RESPONSE[1]
            else:
                c = g * RESPONSE[1] if x & 1 == 0 else b * RESPONSE[2]
            out[row + x] = min(255, int(c * 160.0 + 0.5))
    return bytes(out)


def orientation(pitch, roll, heading):
    """Device axes x, y, z as world vectors (east, north, up) for the angles in degrees."""
    p, r, hd = (math.radians(a) for a in (pitch, roll, heading))
    x = (math.cos(hd), -math.sin(hd), 0.0)
    y = (math.sin(hd), math.cos(hd), 0.0)
    z = (0.0, 0.0, 1.0)
    y, z = (tuple(y[i] * math.cos(p) + z[i] * math.sin(p) for i in range(3)),
            tuple(z[i] * math.cos(p) - y[i] * math.sin(p) for i in range(3)))
    x, z = (tuple(x[i] * math.cos(r) - z[i] * math.sin(r) for i in range(3)),
            tuple(z[i] * math.cos(r) + x[i] * math.sin(r) for i in range(3)))
    return x, y, z


def to_device(v, axes):
    return tuple(sum(v[i] * a[i] for i in range(3)) for a in axes)


class Sensors:
    def __init__(self, emu, lite=False):
        self.emu = emu
        self.lite = lite
        self.accel = (0.0, 0.0, 1.0)
        self.gyro = (0.0, 0.0, 0.0)
        self.mag = FIELD_NT
        self.has_mag = True
        self.light = 1.0
        self.base = None
        self.next_frame = 0.0
        self.lut_key = None
        self.lut = None

    def features(self):
        return 0 if self.lite else F_IMU | F_CAMERA

    def pv_init(self):
        if self.lite:
            return
        u32 = self.emu.u32
        for i, v in enumerate((CAM_W, CAM_H, 1, CAM_W, OFF_CAM_BUF, CAM_BUF_BYTES, CAM_BUFS)):
            u32(OFF_CAMERA + 4 * i, v)
        u32(OFF_CAMERA + 48, CAM_NONE)          # guest_buf
        self.set_tilt(0, 0, 0)

    def render_scene(self):
        """Render the scene (about a second in CPython); called from a background thread."""
        if not self.lite and self.base is None:
            self.base = render_base()

    # ---- IMU ------------------------------------------------------------------------
    def publish_imu(self):
        mm = self.emu.mm
        struct.pack_into("<3i3i3iiI", mm, OFF_IMU + 8,
                         *(int(round(a * 1000)) for a in self.accel),
                         *(int(round(g * 1000)) for g in self.gyro),
                         *(int(round(m)) for m in (self.mag if self.has_mag else (0, 0, 0))),
                         25000, 1 if self.has_mag else 0)
        self.emu.u32(OFF_IMU + 4, self.emu.u32(OFF_IMU + 4) + 1)   # seq

    def set_tilt(self, pitch, roll, heading):
        axes = orientation(pitch, roll, heading)
        self.accel = to_device((0.0, 0.0, 1.0), axes)
        self.mag = to_device(FIELD_NT, axes)
        self.publish_imu()

    def script(self, group, rest):
        """`imu ...` / `camera ...` script verbs.  Returns an error string or None."""
        words = rest.split()
        if not words:
            return "missing arguments"
        verb = words[0]
        try:
            args = [float(a) for a in words[1:]]
        except ValueError:
            return f"bad number in: {rest}"
        if self.lite:
            return None                           # no such device: nothing to drive
        if group == "imu" and verb == "tilt" and len(args) in (2, 3):
            self.set_tilt(args[0], args[1], args[2] if len(args) == 3 else 0.0)
        elif group == "imu" and verb == "accel" and len(args) == 3:
            self.accel = tuple(args)
            self.publish_imu()
        elif group == "imu" and verb == "gyro" and len(args) == 3:
            self.gyro = tuple(args)
            self.publish_imu()
        elif group == "imu" and verb == "nomag" and not args:
            self.has_mag = False
            self.publish_imu()
        elif group == "camera" and verb == "light" and len(args) == 1:
            self.light = max(0.0, args[0])
        else:
            return f"bad arguments: {rest}"
        return None

    # ---- camera ---------------------------------------------------------------------
    def tick(self, now):
        """Called every 10 ms by czrun's ticker thread."""
        if self.lite or self.base is None:
            return
        u32 = self.emu.u32
        c = OFF_CAMERA
        if not u32(c + 28):                      # streaming
            self.next_frame = 0.0
            return
        fps = min(max(u32(c + 32), 1), 30)
        if now < self.next_frame:
            return
        self.next_frame = max(self.next_frame + 1.0 / fps, now) if self.next_frame else now + 1.0 / fps
        exp_us, gain = u32(c + 36) or 10000, u32(c + 40) or 256
        f = exp_us * gain / (10000.0 * 256.0) * self.light
        key = round(f, 4)
        if key != self.lut_key:
            self.lut = bytes(min(255, BLACK + int(v * f + 0.5)) for v in range(256))
            self.lut_key = key
        frame = self.base.translate(self.lut)
        seq = u32(c + 44)
        k = seq + 1
        if k % CAM_BUFS == u32(c + 48):          # guest is reading that buffer: skip it
            k += 1
        off = OFF_CAM_BUF + (k % CAM_BUFS) * CAM_BUF_BYTES
        self.emu.mm[off:off + len(frame)] = frame
        u32(c + 44, k)                           # frame_seq: publish
