#!/usr/bin/env python3
"""Headless test runner for CardputerOS under QEMU raspi3ap.

Starts QEMU with the guest RAM in a shared file, writes the paravirtual (PV)
header so the kernel enables its emulator backends, and then lets you drive
the system from a script: wait for serial output, type keys, take
screenshots (PNG) of the 320x170 LCD, record audio (WAV).

The full interactive experience (device skin, mouse/keyboard, sound, NAT
networking via libslirp, simulated WiFi/BT) is provided by the native bridge
in emu/ loaded into the CardputerZero emulator.  This script is the
dependency-free tool for automated tests.

Examples:
  python3 tools/emu/czrun.py -k build/me/kernel8.img --expect "boot complete" --timeout 10
  python3 tools/emu/czrun.py -k build/me/kernel8.img --sd build/me/sd.img \
      --run "wait boot complete; sleep 1; shot /tmp/a.png; type ls\\n; sleep 1; shot /tmp/b.png"
  python3 tools/emu/czrun.py -k ... --no-pv          # plain QEMU (CZ_PLATFORM_QEMU)
  python3 tools/emu/czrun.py -k ... --net --trace-net \
      --run "wait DHCP ACK; host nc -z 127.0.0.1 2222"   # libslirp NAT via emu/build/czhelper

Networking (--net): spawns emu/build/czhelper (built on demand with cmake), which
serves the PV net rings through libslirp (guest 10.0.2.15/24, gateway 10.0.2.2,
DNS 10.0.2.3, DHCP), the simulated WiFi access points (CardputerNet / WPA2
"cardputer", CafeFree / open, Neighbor-5G / WPA2 "neighbor5g") and the Bluetooth
controller.  The link is up once the guest associates with an access point
(--net-link-up: up from boot).  Host forwards: 127.0.0.1:2222 -> guest:22
(--ssh-port, falls back to a free port when busy) plus --hostfwd SPEC (QEMU
syntax, e.g. tcp:8080-:80 or udp:127.0.0.1:5353-:53).  Helper log lines are
part of the log, so scripts can `wait net: link up` or `wait DHCP ACK`
(with --trace-net).  If port 2222 is taken (e.g. by another emulator) a free port is
used and a WARNING printed: scripts should connect to $SSH_PORT.

Script commands (separated by ';' or newlines, via --run or --script FILE):
  wait <regex>         wait until the serial log matches (uses --timeout); searches the whole log
  waitnew <regex>      same, but only output that arrived after the last input/control command
  sleep <seconds>
  type <text>          type text (\\n = Enter, \\t = Tab, \\b = Backspace, \\e = Esc)
  key <NAME>[+mods]    press+release a key: e.g. key UP, key ENTER, key c+ctrl, key 2+shift, key SPACE;
                       printable keys carry their character (SPACE ' ', ENTER '\\r', a+shift 'A')
  matrix <row> <col>   press+release a raw TCA8418 matrix position
  matrix_down <r> <c>  press (and hold) a matrix position; matrix_up <r> <c> releases it
  key_down <NAME>[+mods] / key_up <NAME>[+mods]   hold / release a translated key
  serial <text>        send text (UTF-8) to the serial console (\\n = Enter, \\r, \\t, \\b, \\e = ESC,
                       \\x3b = ';'); spaces are kept; serial "text; with semicolons\\n" quotes it
  serialhex <hex>      send raw bytes to the serial console, e.g. serialhex 03 (Ctrl-C)
  pvcon <text>         send text to the guest console through the PV console ring (lossless)
  shot <file.png>      screenshot of the LCD
  expect_fb_changed    fail unless the frame counter advanced since the last shot
  battery <pct>        set simulated battery percentage
  power                press the power button
  host <shell cmd>     run a host command (fails the script if it exits != 0);
                       $SSH_PORT is the forwarded ssh port with --net
  ap_down <SSID>       (--net) take a simulated access point off the air: an associated guest
                       loses the link, scans no longer list it; ap_up <SSID> brings it back
  link up|down         (--net) force the network link state
  btdev connect NAME   (--net) a simulated Bluetooth device (BT = "BT Keyboard", LE = "LE Keyboard",
                       CZ = headphones) connects to the guest; btdev drop NAME: its link is lost;
                       btdev report NAME HEX: a keyboard sends a HID report (01 mods 00 keys...)
  usb connect [hs|fs]  plug a USB host ("the PC") into the device port, enumerate, probe the disk
                       (guest exports it with `usbmsc start -f`; tools/emu/usbhost.py)
  usb copy HOST PATH   copy a host file onto the exported FAT volume like a PC (mtools)
  usb read PATH HOST   copy a file from the exported volume to the host
  usb eject | usb disconnect | usb info | usb ls [PATH] | usb sync | usb bench [MiB]
                       eject the medium (START STOP UNIT) / unplug / show descriptors / list a
                       directory / SYNCHRONIZE CACHE / read throughput
  imu tilt <pitch> <roll> [heading] | imu accel <x> <y> <z> | imu gyro <x> <y> <z> | imu nomag
                       simulated IMU orientation (degrees), raw acceleration (g), rotation (deg/s);
                       no magnetometer (tools/emu/czsensors.py)
  ir nec <addr> <cmd> [repeats] | ir raw <us> <us> ... | ir loop on|off
                       a remote control in front of the infrared receiver (the guest must be listening);
                       loop: the receiver sees what the guest sends (tools/emu/czir.py)
  camera light <f>     simulated camera scene brightness (1 = daylight scene)
  sd eject | sd insert [IMAGE]
                       (--sd) pull the SD card out / put one in (default: the --sd image), through QMP.
                       IMAGE is a raw image with a power-of-two size, as for --sd
  hdmi plug|unplug     (--hdmi) plug the emulated HDMI monitor in / pull it out
  mouse move <dx> <dy> | mouse at <x> <y> | mouse abs <x> <y> | mouse down|up|click|dclick [left|right|middle]
        | mouse wheel <n>    (--mouse) USB mouse / tablet input through QMP: relative motion,
                       a position in screen pixels (the HDMI mode with --hdmi, else the LCD's
                       320x170; tablet only), raw 0..32767 axes, buttons, wheel detents (+ = up)
  usbkey <KEY>[+mods]  (--usbkbd) press+release a key of the USB keyboard: a QEMU qcode (a, 1, ret,
                       esc, tab, spc, backspace, up, home, f5, kp_1, caps_lock, num_lock, ro, yen,
                       henkan, meta_l, ...) or one character; mods shift, ctrl, alt, meta, altgr:
                       usbkey c+ctrl, usbkey 2+shift
  usbkey_down <KEY>[+mods] / usbkey_up <KEY>[+mods]   hold / release it (key repeat)
  usbtype <text>       (--usbkbd) type text on the USB keyboard as a US keyboard would
                       (\\n = Enter, \\t = Tab, \\b = Backspace, \\e = Esc)
  hshot <file.png> [scale]   screenshot of the HDMI output (QEMU's frame buffer); scale may be
                       a fraction (0.5 halves it); black when the output is off
  quit
Model (--lite): the Cardputer Zero Lite has no IMU and no camera; the emulator then does not
announce them (CZPV_F_IMU / CZPV_F_CAMERA) and `imu` / `camera` script verbs do nothing.
Mouse (--mouse [rel|tablet][@PORT], default tablet@1): QEMU's usb-mouse (relative) or usb-tablet
(absolute) on the guest's USB host port (PORT 1, or 1.2 behind a hub from --qemu-arg); the
guest's HID driver binds it.  Input goes through QEMU's QMP socket (input-send-event).
USB keyboard (--usbkbd [PORT], default 1): QEMU's usb-kbd (a boot keyboard) on the guest's USB host
port; with --mouse as well (both on their default ports) a usb-hub goes on port 1 with the mouse
on 1.1 and the keyboard on 1.2.  `usbkey` / `usbtype` drive it through QMP.
HDMI (--hdmi [WxH], default 1920x1080): the guest sees a monitor on the HDMI port
(CZPV_F_HDMI) and scans its desktop out of QEMU's bcm2835 frame buffer; `hshot` saves it.
--hdmi-unplugged starts with the cable out (`hdmi plug` later).
Boot firmware emulation (--fw, tools/emu/czfw.py): the kernel is picked from the --sd card like the
Raspberry Pi firmware does (config.txt + os.txt, tryboot.txt after a tryboot reboot) and QEMU is
restarted on every guest reboot (A/B slots and trial boots of services/update; see docs/modules/update.md).
Exit status: 0 ok, 1 expectation failed / timeout, 2 guest panic.
"""
import argparse
import array
import codecs
import json
import math
import mmap
import os
import re
import shlex
import struct
import subprocess
import sys
import tempfile
import threading
import time
import wave
import zlib

PV_BASE = 0x1B000000
PV_SIZE = 0x01000000
RAM_SIZE = 512 * 1024 * 1024
OFF_HEADER, OFF_DISPLAY, OFF_INPUT, OFF_AUDIO = 0x0, 0x1000, 0x2000, 0x3000
OFF_NET, OFF_WIFI, OFF_BT, OFF_POWER, OFF_CONSOLE = 0x4000, 0x5000, 0x6000, 0x7000, 0x8000
OFF_FB = 0x10000
OFF_AUDIO_RING = 0x100000
OFF_MIC_RING, MIC_RING_BYTES = 0x3F0000, 0x10000
F_MIC = 1 << 13
OFF_NET_RX, OFF_NET_TX, OFF_BT_H2G, OFF_BT_G2H = 0x200000, 0x220000, 0x240000, 0x250000
OFF_CON_H2G, OFF_CON_G2H = 0x260000, 0x270000
NET_SLOTS, NET_SLOT_SIZE, BT_RING_BYTES, CON_RING_BYTES = 64, 2048, 0x10000, 0x10000
F_NET, F_WIFI, F_BT = 1 << 3, 1 << 4, 1 << 5
F_HDMI = 1 << 12
HDR_HDMI_HPD, HDR_HDMI_MODE, HDR_HDMI_FB, HDR_HDMI_WH, HDR_HDMI_PITCH, HDR_HDMI_FMT, HDR_HDMI_SEQ = (
    44, 48, 52, 56, 60, 64, 68)
MAGIC, VERSION = 0x56505A43, 1
REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GUEST_MAGIC = 0x54535547
F_ALL_HOST = (1 << 0) | (1 << 1) | (1 << 2) | (1 << 6) | (1 << 7)   # display input audio power console
LCD_W, LCD_H = 320, 170
INPUT_SLOTS = 128

# Linux input codes (subset) used by `key`
KEYS = {
    "ESC": 1, "BACKSPACE": 14, "TAB": 15, "ENTER": 28, "SPACE": 57, "UP": 103, "DOWN": 108,
    "LEFT": 105, "RIGHT": 106, "HOME": 102, "END": 107, "PAGEUP": 104, "PAGEDOWN": 109,
    "DELETE": 111, "POWER": 116, "F1": 59, "F2": 60, "F3": 61, "F4": 62, "F5": 63, "F6": 64,
    "F7": 65, "F8": 66, "F9": 67, "F10": 68, "F11": 87, "F12": 88, "VOLUMEUP": 115, "VOLUMEDOWN": 114, "MUTE": 113,
    "PLAYPAUSE": 164, "NEXTSONG": 163, "PREVIOUSSONG": 165,
    "BRIGHTNESSUP": 225, "BRIGHTNESSDOWN": 224, "MENU": 139,
}
LETTER_CODES = dict(zip("qwertyuiop", range(16, 26)))
LETTER_CODES.update(zip("asdfghjkl", range(30, 39)))
LETTER_CODES.update(zip("zxcvbnm", range(44, 51)))
DIGIT_CODES = {"1": 2, "2": 3, "3": 4, "4": 5, "5": 6, "6": 7, "7": 8, "8": 9, "9": 10, "0": 11}
PUNCT_CODES = {"-": 12, "=": 13, "[": 26, "]": 27, ";": 39, "'": 40, "`": 41, "\\": 43, ",": 51,
               ".": 52, "/": 53, " ": 57}
MOD_SHIFT, MOD_CTRL, MOD_ALT, MOD_FN, MOD_SYM = 1, 2, 4, 8, 16
MOD_NAMES = {"shift": MOD_SHIFT, "ctrl": MOD_CTRL, "alt": MOD_ALT, "fn": MOD_FN, "sym": MOD_SYM}
# characters carried by named keys (include/cz/keys.h: Enter '\r', Tab '\t', BS '\b', Esc 0x1b)
NAMED_CHARS = {"SPACE": " ", "ENTER": "\r", "TAB": "\t", "BACKSPACE": "\b", "ESC": "\x1b"}
# named punctuation keys -> their unshifted character
KEY_ALIASES = {"MINUS": "-", "EQUAL": "=", "LEFTBRACE": "[", "RIGHTBRACE": "]", "SEMICOLON": ";",
               "APOSTROPHE": "'", "GRAVE": "`", "BACKSLASH": "\\", "COMMA": ",", "DOT": ".",
               "PERIOD": ".", "SLASH": "/"}
SHIFTED_CHARS = dict(zip("1234567890-=[];'`\\,./", '!@#$%^&*()_+{}:"~|<>?'))


def char_to_code(ch):
    lo = ch.lower()
    if lo in LETTER_CODES:
        return LETTER_CODES[lo], (MOD_SHIFT if ch.isupper() else 0)
    if ch in DIGIT_CODES:
        return DIGIT_CODES[ch], 0
    if ch in PUNCT_CODES:
        return PUNCT_CODES[ch], 0
    shifted = {"!": "1", "@": "2", "#": "3", "$": "4", "%": "5", "^": "6", "&": "7", "*": "8",
               "(": "9", ")": "0", "_": "-", "+": "=", "{": "[", "}": "]", ":": ";", '"': "'",
               "~": "`", "|": "\\", "<": ",", ">": ".", "?": "/"}
    if ch in shifted:
        c, _ = char_to_code(shifted[ch])
        return c, MOD_SHIFT
    if ch == "\n":
        return KEYS["ENTER"], 0
    if ch == "\t":
        return KEYS["TAB"], 0
    if ch == "\b":
        return KEYS["BACKSPACE"], 0
    if ch == "\x1b":
        return KEYS["ESC"], 0
    return 0, 0


def parse_key(spec):
    """'NAME[+mod...]' -> (code, mods, ch).  NAME is a KEYS name (ENTER, SPACE, UP, F1, ...), a
    punctuation name (MINUS, SLASH, ...) or a single character; ch is the character the key
    produces with these modifiers (Shift applies, Ctrl/Alt/Fn keep the base character)."""
    if spec == "+" or spec.startswith("++"):          # the '+' key itself
        name, mods = "+", [x for x in spec[2:].split("+") if x]
    else:
        name, *mods = spec.split("+")
    m = 0
    for x in mods:
        if x.lower() not in MOD_NAMES:
            raise ValueError(f"unknown modifier '{x}' in '{spec}'")
        m |= MOD_NAMES[x.lower()]
    up = name.upper()
    if up in KEY_ALIASES:
        name = KEY_ALIASES[up]
    elif up in KEYS:
        return KEYS[up], m, ord(NAMED_CHARS.get(up, "\0"))
    if len(name) != 1:
        raise ValueError(f"unknown key '{name}'")
    code, sm = char_to_code(name.lower() if name.isalpha() else name)
    if not code:
        raise ValueError(f"no key for '{name}'")
    m |= sm
    base = name.lower() if name.isalpha() else name
    if m & MOD_SHIFT:
        ch = base.upper() if base.isalpha() else SHIFTED_CHARS.get(base, base)
    else:
        ch = base
    return code, m, ord(ch)


QUOTABLE = ("serial", "type", "pvcon", "usbtype")


def split_script(script):
    """Split a script into (cmd, arg) on ';' and newlines.  serial/type/pvcon take their argument
    verbatim (inner and trailing spaces kept) or double-quoted: serial "play /sd/a b.mp3\\n"
    (quoted text may contain ';'; \\" is a literal quote).  Other commands get a stripped argument."""
    out, i, n = [], 0, len(script)
    while i < n:
        while i < n and script[i] in " \t\r\n;":
            i += 1
        if i >= n:
            break
        m = re.match(r"(serial|type|pvcon)[ \t]+\"", script[i:])
        if m:
            j, buf = i + m.end(), []
            while j < n and script[j] != '"':
                if script[j] == "\\" and j + 1 < n:
                    buf.append('"' if script[j + 1] == '"' else script[j:j + 2])
                    j += 2
                    continue
                buf.append(script[j])
                j += 1
            if j >= n:
                raise ValueError(f"unterminated quote in: {script[i:i + 60]}")
            out.append((m.group(1), "".join(buf)))
            i = j + 1
            continue
        j = i
        while j < n and script[j] not in ";\n":
            j += 1
        piece = script[i:j].rstrip("\r")
        i = j
        if piece.lstrip().startswith("#"):
            continue
        cmd, _, rest = piece.partition(" ")
        out.append((cmd, rest if cmd in QUOTABLE else rest.strip()))
    return out


_RGB565_LUT = None


def write_png_fast(path, data, w, h, pitch, fmt, scale=1.0):
    """PNG of a frame buffer (RGB565 or XRGB8888) at any scale (nearest)."""
    global _RGB565_LUT
    ow, oh = max(1, int(w * scale)), max(1, int(h * scale))
    xs = [min(w - 1, int(x / scale)) for x in range(ow)]
    rows = []
    if fmt == 16:
        if _RGB565_LUT is None:
            _RGB565_LUT = [bytes((((c >> 11) & 31) * 255 // 31, ((c >> 5) & 63) * 255 // 63,
                                  (c & 31) * 255 // 31)) for c in range(65536)]
        lut = _RGB565_LUT
        for y in range(oh):
            sy = min(h - 1, int(y / scale))
            px = struct.unpack_from("<%dH" % w, data, sy * pitch)
            rows.append(b"\x00" + b"".join(lut[px[x]] for x in xs))
    else:
        for y in range(oh):
            sy = min(h - 1, int(y / scale))
            px = struct.unpack_from("<%dI" % w, data, sy * pitch)
            rows.append(b"\x00" + b"".join(bytes(((px[x] >> 16) & 255, (px[x] >> 8) & 255, px[x] & 255))
                                            for x in xs))

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", ow, oh, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(b"".join(rows), 6)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def write_png(path, rgb565_bytes, w, h, scale=1):
    rows = []
    px = struct.unpack("<%dH" % (w * h), rgb565_bytes)
    for y in range(h):
        row = bytearray()
        for x in range(w):
            c = px[y * w + x]
            r, g, b = (c >> 11) & 31, (c >> 5) & 63, c & 31
            rgb = bytes(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)))
            row += rgb * scale
        for _ in range(scale):
            rows.append(b"\x00" + bytes(row))
    raw = b"".join(rows)

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w * scale, h * scale, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


class Emu:
    def __init__(self, args):
        self.args = args
        self.log = ""
        self.log_lock = threading.Lock()
        self.proc = None
        self.mm = None
        self.last_frame_seq = 0
        self.stop = False
        self.audio_frames = bytearray()
        self.audio_parts = []                            # (offset in audio_frames, rate, channels)
        self.audio_rate = 48000
        self.audio_channels = 2
        self.audio_clock = None
        self.mic_clock = None
        self.mic_phase = 0
        self.mic_pcm = None                              # --mic FILE: (rate, samples)
        self.helper = None
        self.ssh_port = 0
        self.qmp = None
        self.qmp_path = None
        self.mouse_buttons = set()
        self.usbkbd_held = []
        import czsensors                                       # simulated IMU + camera
        self.sensors = czsensors.Sensors(self, lite=args.lite)
        import czir                                            # simulated infrared
        self.ir = czir.Infrared(self)

    # ---- PV helpers -------------------------------------------------------
    def u32(self, off, val=None):
        # One access of 4 bytes. struct's "<I" goes byte by byte: the guest could see half of a new ring position, and
        # its sound then stood still for good.
        if val is None:
            return self.words[off // 4]
        self.words[off // 4] = val & 0xFFFFFFFF

    def start(self):
        import czir
        a = self.args
        self.tmpdir = tempfile.mkdtemp(prefix="czrun-")
        self.shm = os.path.join(self.tmpdir, "ram.shm")
        with open(self.shm, "wb") as f:
            f.truncate(RAM_SIZE)
        fd = os.open(self.shm, os.O_RDWR)
        self.mm = mmap.mmap(fd, PV_SIZE, offset=PV_BASE)
        self.words = memoryview(self.mm).cast("I")
        os.close(fd)
        if not a.no_pv:
            self.u32(OFF_HEADER + 0, MAGIC)
            self.u32(OFF_HEADER + 4, VERSION)
            self.u32(OFF_HEADER + 8, F_ALL_HOST | F_MIC | self.sensors.features() | czir.F_IR | (F_HDMI if a.hdmi else 0))
            if a.hdmi:
                hw, hh = (int(v) for v in a.hdmi.lower().split("x"))
                self.u32(OFF_HEADER + HDR_HDMI_MODE, (hw << 16) | hh)
                self.u32(OFF_HEADER + HDR_HDMI_HPD, 0 if a.hdmi_unplugged else 1)
            struct.pack_into("<Q", self.mm, OFF_HEADER + 24, int(time.time()))
            self.u32(OFF_AUDIO + 40, 1 if a.headphones else 0)
            self.u32(OFF_POWER + 0, a.battery)
            self.u32(OFF_POWER + 4, 3700 + a.battery * 5)
            # host-initialised ring geometry (net slots, BT / console byte rings)
            for ring in (OFF_NET + 12, OFF_NET + 28):          # czpv_net.rx / .tx
                self.u32(ring + 8, NET_SLOTS)
                self.u32(ring + 12, NET_SLOT_SIZE)
            for ring in (OFF_BT + 16, OFF_BT + 32):            # czpv_bt.h2g / .g2h
                self.u32(ring + 8, BT_RING_BYTES)
            for ring in (OFF_CONSOLE + 0, OFF_CONSOLE + 16):   # czpv_console.h2g / .g2h
                self.u32(ring + 8, CON_RING_BYTES)
            import usbhost                                    # USB device port: rings + CZPV_F_USB
            usbhost.pv_init(self.mm)
            self.sensors.pv_init()
            self.sensors.render_scene()
            if a.net:
                self.start_helper()
        cmd = [a.qemu, "-M", "raspi3ap,memory-backend=ram0",
               "-object", f"memory-backend-file,id=ram0,size=512M,mem-path={self.shm},share=on",
               "-kernel", a.kernel, "-display", "none", "-monitor", "none",
               "-serial", "stdio", "-serial", "null"]
        if a.sd:
            cmd += ["-drive", f"if=sd,format=raw,file={a.sd}"]
            self.qmp_path = os.path.join(self.tmpdir, "qmp.sock")     # `sd eject` / `sd insert`
        usb_devs = []
        if a.mouse:
            kind, _, port = a.mouse.partition("@")
            dev = {"rel": "usb-mouse", "mouse": "usb-mouse", "tablet": "usb-tablet"}.get(kind)
            if not dev:
                raise SystemExit(f"czrun: --mouse {a.mouse}: rel or tablet")
            usb_devs.append([dev, "czmouse", port or "1"])
        if a.usbkbd:
            usb_devs.append(["usb-kbd", "czkbd", a.usbkbd])
        if len(usb_devs) == 2 and all(d[2] == "1" for d in usb_devs):
            # one root port: put both behind a hub
            usb_devs = [["usb-hub", "czhub", "1"]] + [[d[0], d[1], f"1.{i + 1}"] for i, d in enumerate(usb_devs)]
        if usb_devs:
            self.qmp_path = os.path.join(self.tmpdir, "qmp.sock")
        if self.qmp_path:
            cmd += ["-qmp", f"unix:{self.qmp_path},server=on,wait=off"]
        if a.gdb:
            cmd += ["-s", "-S"]
        cmd += a.qemu_arg
        for dev, ident, port in usb_devs:                     # after a hub from --qemu-arg
            cmd += ["-device", f"{dev},id={ident},port={port}"]
        self.proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.PIPE)
        # watchdog in its own session: kills QEMU if czrun dies without cleaning up (SIGKILL)
        me, q = os.getpid(), self.proc.pid
        subprocess.Popen(["/bin/sh", "-c", f"while kill -0 {me} 2>/dev/null && kill -0 {q} 2>/dev/null; do "
                          f"sleep 1; done; kill -0 {me} 2>/dev/null || kill -TERM {q} 2>/dev/null"],
                         stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                         start_new_session=True, close_fds=True)
        threading.Thread(target=self._reader, daemon=True).start()
        threading.Thread(target=self._ticker, daemon=True).start()

    # ---- networking helper (emu/build/czhelper) ------------------------------
    def find_helper(self):
        a = self.args
        if a.helper:
            return a.helper
        path = os.path.join(REPO, "emu", "build", "czhelper")
        srcs = []
        for d in ("core", "helper", "include", "sim"):
            for root, _, files in os.walk(os.path.join(REPO, "emu", d)):
                srcs += [os.path.join(root, f) for f in files]
        newest = max((os.path.getmtime(f) for f in srcs), default=0)
        if os.path.exists(path) and os.path.getmtime(path) >= newest:
            return path
        # (re)build on demand; serialise concurrent czrun instances
        import fcntl
        os.makedirs(os.path.join(REPO, "emu", "build"), exist_ok=True)
        with open(os.path.join(REPO, "emu", "build", ".czhelper.lock"), "w") as lk:
            fcntl.flock(lk, fcntl.LOCK_EX)
            if not (os.path.exists(path) and os.path.getmtime(path) >= newest):
                print("[czrun] building emu/build/czhelper ...", flush=True)
                bdir = os.path.join(REPO, "emu", "build")
                if not os.path.exists(os.path.join(bdir, "CMakeCache.txt")):
                    subprocess.run(["cmake", "-S", os.path.join(REPO, "emu"), "-B", bdir],
                                   check=True, stdout=subprocess.DEVNULL)
                subprocess.run(["cmake", "--build", bdir, "--target", "czhelper", "-j4"], check=True,
                               stdout=subprocess.DEVNULL)
        return path

    def start_helper(self):
        a = self.args
        cmd = [self.find_helper(), "--shm", self.shm, "--offset", hex(PV_BASE), "--ppid", str(os.getpid()),
               "--ssh-port", str(a.ssh_port)]
        for f in a.hostfwd:
            cmd += ["--hostfwd", f]
        if a.net_link_up:
            cmd.append("--link-up")
        if a.trace_net:
            cmd.append("--trace-net")
        self.helper = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, stdin=subprocess.PIPE)
        t0 = time.time()
        while True:
            line = self.helper.stdout.readline().decode("utf-8", "replace").strip()
            if not line:
                if self.helper.poll() is not None or time.time() - t0 > 10:
                    err = self.helper.stderr.read().decode("utf-8", "replace") if self.helper.poll() is not None else ""
                    raise RuntimeError("czhelper failed to start: " + err)
                continue
            if line.startswith("czhelper: fwd "):
                fwd = line[len("czhelper: fwd "):]
                print(f"[czrun] net forward: {fwd}")
                parts = fwd.split()
                if len(parts) >= 4 and parts[0] == "tcp" and parts[3].endswith(":22"):
                    self.ssh_port = int(parts[1].rsplit(":", 1)[1])
            elif line.startswith("czhelper: ready"):
                print(f"[czrun] {line[len('czhelper: '):]}", flush=True)
                break
        if self.ssh_port:
            os.environ["SSH_PORT"] = str(self.ssh_port)
            if a.ssh_port and self.ssh_port != a.ssh_port:
                print(f"[czrun] WARNING: host port {a.ssh_port} is busy (another emulator?); guest ssh is on "
                      f"port {self.ssh_port}: use $SSH_PORT, not {a.ssh_port}", flush=True)
        threading.Thread(target=self._helper_reader, daemon=True).start()

    def helper_control(self, line, timeout=5):
        """Send a control command to czhelper (ap_down SSID, ap_up SSID, link up|down) and wait
        for its acknowledgement in the helper log."""
        if not self.helper or self.helper.poll() is not None:
            print(f"\n[czrun] FAIL: `{line}` needs --net (czhelper)")
            return False
        cmd, _, arg = line.partition(" ")
        if cmd in ("link", "btdev"):
            arg = arg.strip()
            ok_rx = re.escape(f"control: {cmd} {arg} ok")
        else:
            ok_rx = re.escape(f"wifi: AP {arg.strip()} ") + ("back on the air" if cmd == "ap_up" else "off the air")
        with self.log_lock:
            start = len(self.log)
        self.helper.stdin.write((f"{cmd} {arg.strip()}\n").encode())
        self.helper.stdin.flush()
        t0 = time.time()
        while time.time() - t0 < timeout:
            with self.log_lock:
                tail = self.log[start:]
            if re.search(ok_rx, tail):
                return True
            if "control: bad command" in tail:
                break
            time.sleep(0.02)
        print(f"\n[czrun] FAIL: czhelper rejected `{line}` (APs: CardputerNet CafeFree Neighbor-5G)")
        return False

    def _helper_reader(self):
        for raw in self.helper.stderr:
            text = raw.decode("utf-8", "replace")
            with self.log_lock:
                self.log += text
            if not self.args.quiet:
                sys.stdout.write(text)
                sys.stdout.flush()

    def _reader(self):
        dec = codecs.getincrementaldecoder("utf-8")(errors="replace")   # chars split across reads
        while True:
            ch = self.proc.stdout.read1(4096) if hasattr(self.proc.stdout, "read1") else self.proc.stdout.read(1)
            if not ch:
                break
            text = dec.decode(ch).replace("\r", "")
            with self.log_lock:
                self.log += text
            if not self.args.quiet:
                sys.stdout.write(text)
                sys.stdout.flush()

    def _ticker(self):
        n = 0
        while not self.stop:
            if not self.args.no_pv:
                struct.pack_into("<Q", self.mm, OFF_HEADER + 24, int(time.time()))
                self._drain_audio()
                self._feed_mic()
                self.sensors.tick(time.monotonic())
                self.ir.tick()
            time.sleep(0.01)
            n += 1

    def _drain_audio(self):
        a = OFF_AUDIO
        if not self.u32(a + 0):  # enabled
            return
        rate, ch = self.u32(a + 4), self.u32(a + 8)
        ring_off, ring_bytes = self.u32(a + 16) or OFF_AUDIO_RING, self.u32(a + 20) or 0x100000
        wpos, rpos = self.u32(a + 24), self.u32(a + 28)
        avail = (wpos - rpos) & 0xFFFFFFFF
        if avail == 0 or avail > ring_bytes:
            return
        # consume at real-time rate so the guest sees realistic back-pressure
        self.audio_rate, self.audio_channels = rate or 48000, ch or 2
        frame = 2 * self.audio_channels
        if not self.args.audio_fast:
            now = time.monotonic()
            if self.audio_clock is None or now - self.audio_clock > 0.25:
                self.audio_clock = now - 0.05            # (re)start: allow a 50 ms burst
            budget = int((now - self.audio_clock) * self.audio_rate) * frame
            avail = min(avail, budget - budget % frame)
            if avail <= 0:
                return
            self.audio_clock += avail / frame / self.audio_rate
        start = rpos % ring_bytes
        first = min(avail, ring_bytes - start)
        data = bytes(self.mm[ring_off + start: ring_off + start + first])
        if first < avail:
            data += bytes(self.mm[ring_off: ring_off + avail - first])
        if self.args.audio:
            if not self.audio_parts or self.audio_parts[-1][1:] != (self.audio_rate, self.audio_channels):
                self.audio_parts.append((len(self.audio_frames), self.audio_rate, self.audio_channels))
            self.audio_frames += data
        self.u32(a + 28, rpos + avail)

    def _feed_mic(self):
        """The simulated microphones: --mic FILE.wav, or a tone (440 Hz built in, 1000 Hz headset)."""
        a = OFF_AUDIO + 44
        src, rate = self.u32(a), self.u32(a + 4)
        if not src or not rate:
            self.mic_clock = None
            return
        now = time.monotonic()
        if self.mic_clock is None:
            self.mic_clock, self.mic_phase = now, 0
        n = int((now - self.mic_clock) * rate)
        w, r = self.u32(a + 8), self.u32(a + 12)
        room = (MIC_RING_BYTES - ((w - r) & 0xFFFFFFFF)) // 2
        if n <= 0 or room <= 0:
            return
        self.mic_clock += n / rate
        n = min(n, room)
        if self.args.mic:
            if self.mic_pcm is None:
                with wave.open(self.args.mic, "rb") as f:
                    pcm = array.array("h", f.readframes(f.getnframes()))
                    self.mic_pcm = f.getframerate(), pcm[::f.getnchannels()]
            fr, pcm = self.mic_pcm
            out = [pcm[int((self.mic_phase + i) * fr / rate) % len(pcm)] for i in range(n)]
        else:
            k = 2 * math.pi * (1000 if src == 2 else 440) / rate
            out = [int(8000 * math.sin(k * (self.mic_phase + i))) for i in range(n)]
        self.mic_phase += n
        data = struct.pack(f"<{n}h", *out)
        off = w % MIC_RING_BYTES
        first = min(len(data), MIC_RING_BYTES - off)
        self.mm[OFF_MIC_RING + off: OFF_MIC_RING + off + first] = data[:first]
        if first < len(data):
            self.mm[OFF_MIC_RING: OFF_MIC_RING + len(data) - first] = data[first:]
        self.u32(a + 8, w + len(data))

    # ---- actions -------------------------------------------------------------
    def guest_state(self):
        return self.u32(OFF_HEADER + 32)

    def wait(self, pattern, timeout, start=0):
        rx = re.compile(pattern)
        t0 = time.time()
        while time.time() - t0 < timeout:
            with self.log_lock:
                if rx.search(self.log, start):
                    return True
            if self.proc.poll() is not None:
                return False
            if "KERNEL PANIC" in self.log and not self.args.panic_ok:
                return False
            if not self.args.no_pv and self.guest_state() == 4:      # CZPV_STATE_POWEROFF
                with self.log_lock:
                    ok = rx.search(self.log, start) is not None
                if not ok:
                    print("\n[czrun] guest powered off")
                return ok
            time.sleep(0.05)
        return False

    def pvcon_write(self, data, timeout=5):
        """Feed bytes to the guest console through the PV console h2g byte ring."""
        ring = OFF_CONSOLE + 0
        t0 = time.time()
        while data:
            size = self.u32(ring + 8) or CON_RING_BYTES
            head, tail = self.u32(ring), self.u32(ring + 4)
            space = size - ((head - tail) & 0xFFFFFFFF)
            if space <= 0:
                if time.time() - t0 > timeout:
                    return False
                time.sleep(0.01)
                continue
            n = min(space, len(data))
            for i in range(n):
                self.mm[OFF_CON_H2G + (head + i) % size] = data[i]
            self.u32(ring, head + n)
            data = data[n:]
        return True

    def push_event(self, typ, pressed, row=0, col=0, code=0, mods=0, ch=0):
        base = OFF_INPUT
        for _ in range(200):
            head, tail = self.u32(base), self.u32(base + 4)
            if ((head - tail) & 0xFFFFFFFF) < INPUT_SLOTS:
                break
            time.sleep(0.01)
        slot = base + 16 + (head % INPUT_SLOTS) * 16
        struct.pack_into("<BBBBHBBII", self.mm, slot, typ, pressed, row, col, code, mods, 0, ch, 0)
        self.u32(base, head + 1)

    def key(self, code, mods=0, ch=0):
        self.push_event(2, 1, code=code, mods=mods, ch=ch)
        time.sleep(0.03)
        self.push_event(2, 0, code=code, mods=mods, ch=0)
        time.sleep(0.03)

    def type_text(self, text):
        for c in text:
            code, mods = char_to_code(c)
            uc = ord(c) if (c.isprintable() and c != "\n") else (13 if c == "\n" else (8 if c == "\b" else (9 if c == "\t" else (27 if c == "\x1b" else 0))))
            self.key(code, mods, uc)

    def hdmi_screenshot(self, path, scale=0.5):
        """Save the HDMI picture; returns a description or None when nothing is shown."""
        fb = self.u32(OFF_HEADER + HDR_HDMI_FB)
        wh = self.u32(OFF_HEADER + HDR_HDMI_WH)
        pitch = self.u32(OFF_HEADER + HDR_HDMI_PITCH)
        fmt = self.u32(OFF_HEADER + HDR_HDMI_FMT)
        w, h = wh >> 16, wh & 0xFFFF
        if not fb or not w or not h or not pitch:
            mode = self.u32(OFF_HEADER + HDR_HDMI_MODE) or (1920 << 16 | 1080)
            w, h = mode >> 16, mode & 0xFFFF
            write_png_fast(path, bytes(w * 2), w, 1, 0, 16, scale)    # black (output off)
            return None
        base = fb & ~(mmap.PAGESIZE - 1)
        size = (fb - base) + pitch * h
        fd = os.open(self.shm, os.O_RDONLY)
        try:
            m = mmap.mmap(fd, size, offset=base, prot=mmap.PROT_READ)
        finally:
            os.close(fd)
        try:
            data = bytes(m[fb - base: fb - base + pitch * h])
        finally:
            m.close()
        write_png_fast(path, data, w, h, pitch, fmt, scale)
        return f"{w}x{h} {'RGB565' if fmt == 16 else 'XRGB8888'}"

    def screenshot(self, path):
        fb = bytes(self.mm[OFF_FB: OFF_FB + LCD_W * LCD_H * 2])
        write_png(path, fb, LCD_W, LCD_H, self.args.scale)
        seq = self.u32(OFF_DISPLAY + 16)
        changed = seq != self.last_frame_seq
        self.last_frame_seq = seq
        return changed

    # ---- mouse through QMP (--mouse) -----------------------------------------
    def qmp_cmd(self, cmd, args=None):
        import socket
        if self.qmp is None:
            t0 = time.time()
            while True:
                try:
                    sk = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                    sk.connect(self.qmp_path)
                    break
                except OSError:
                    sk.close()
                    if time.time() - t0 > 5:
                        raise
                    time.sleep(0.1)
            self.qmp = sk.makefile("rw")
            self.qmp.readline()                               # greeting
            self._qmp_send("qmp_capabilities")
        return self._qmp_send(cmd, args)

    def _qmp_send(self, cmd, args=None):
        msg = {"execute": cmd}
        if args is not None:
            msg["arguments"] = args
        self.qmp.write(json.dumps(msg) + "\n")
        self.qmp.flush()
        while True:
            line = self.qmp.readline()
            if not line:
                raise OSError("QMP closed")
            r = json.loads(line)
            if "return" in r:
                return r["return"]
            if "error" in r:
                raise OSError(f"QMP {cmd}: {r['error'].get('desc', r['error'])}")

    # ---- SD card through QMP: pull it out, put one in ------------------------
    def sdcard(self, rest):
        w = shlex.split(rest)
        if not self.args.sd:
            return "needs --sd"
        if w[:1] == ["eject"]:
            self.qmp_cmd("eject", {"device": "sd0", "force": True})
        elif w[:1] == ["insert"]:
            self.qmp_cmd("blockdev-change-medium", {"device": "sd0", "format": "raw",
                                                    "filename": os.path.abspath(w[1] if len(w) > 1 else self.args.sd)})
        else:
            return "eject | insert [IMAGE]"
        return None

    def mouse(self, rest):
        a = self.args
        if not a.mouse:
            return "needs --mouse"
        w = rest.split()
        if not w:
            return "mouse what?"
        verb, args = w[0], w[1:]
        ev = []
        btn = (args[0] if args and verb in ("down", "up", "click", "dclick") else "left").lower()
        if btn not in ("left", "right", "middle", "side", "extra"):
            return f"unknown button {btn}"
        def press(down):
            ev.append({"type": "btn", "data": {"down": down, "button": btn}})
        if verb == "move" and len(args) == 2:
            ev += [{"type": "rel", "data": {"axis": "x", "value": int(args[0])}},
                   {"type": "rel", "data": {"axis": "y", "value": int(args[1])}}]
        elif verb in ("at", "abs") and len(args) == 2:
            x, y = int(args[0]), int(args[1])
            if verb == "at":
                if a.hdmi and not a.hdmi_unplugged:
                    sw, sh = (int(v) for v in a.hdmi.lower().split("x"))
                else:
                    sw, sh = 320, 170
                # the guest maps v -> v * (size - 1) / 32767 (rounded down): aim at the pixel
                x = -(-x * 32767 // max(sw - 1, 1))
                y = -(-y * 32767 // max(sh - 1, 1))
            ev += [{"type": "abs", "data": {"axis": "x", "value": max(0, min(32767, x))}},
                   {"type": "abs", "data": {"axis": "y", "value": max(0, min(32767, y))}}]
        elif verb == "down":
            press(True)
        elif verb == "up":
            press(False)
        elif verb in ("click", "dclick"):
            for _ in range(2 if verb == "dclick" else 1):
                self.qmp_cmd("input-send-event", {"events": [{"type": "btn", "data": {"down": True, "button": btn}}]})
                time.sleep(0.05)
                self.qmp_cmd("input-send-event", {"events": [{"type": "btn", "data": {"down": False, "button": btn}}]})
                time.sleep(0.08)
            return None
        elif verb == "wheel" and len(args) == 1:
            n = int(args[0])
            b = "wheel-up" if n > 0 else "wheel-down"
            for _ in range(abs(n)):
                self.qmp_cmd("input-send-event", {"events": [{"type": "btn", "data": {"down": True, "button": b}}]})
                self.qmp_cmd("input-send-event", {"events": [{"type": "btn", "data": {"down": False, "button": b}}]})
                time.sleep(0.03)
            return None
        else:
            return f"bad mouse command: {rest}"
        self.qmp_cmd("input-send-event", {"events": ev})
        return None

    # ---- USB keyboard through QMP (--usbkbd) --------------------------------
    US_SHIFTED = {'!': '1', '@': '2', '#': '3', '$': '4', '%': '5', '^': '6', '&': '7', '*': '8', '(': '9',
                  ')': '0', '_': 'minus', '+': 'equal', '{': 'bracket_left', '}': 'bracket_right', '|': 'backslash',
                  ':': 'semicolon', '"': 'apostrophe', '~': 'grave_accent', '<': 'comma', '>': 'dot', '?': 'slash'}
    US_PLAIN = {'-': 'minus', '=': 'equal', '[': 'bracket_left', ']': 'bracket_right', '\\': 'backslash',
                ';': 'semicolon', "'": 'apostrophe', '`': 'grave_accent', ',': 'comma', '.': 'dot', '/': 'slash',
                ' ': 'spc', '\n': 'ret', '\r': 'ret', '\t': 'tab', '\b': 'backspace', '\x1b': 'esc'}
    QMOD = {"shift": "shift", "ctrl": "ctrl", "alt": "alt", "meta": "meta_l", "altgr": "alt_r",
            "shift_r": "shift_r", "ctrl_r": "ctrl_r", "meta_r": "meta_r"}

    def _qkeys(self, events):
        self.qmp_cmd("input-send-event", {"events": [
            {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": q}}} for q, down in events]})

    def _char_qcode(self, c):
        if c.isalpha() and c.isascii():
            return c.lower(), c.isupper()
        if c.isdigit():
            return c, False
        if c in self.US_SHIFTED:
            return self.US_SHIFTED[c], True
        if c in self.US_PLAIN:
            return self.US_PLAIN[c], False
        return None, False

    def usbkey(self, verb, rest):
        if not self.args.usbkbd:
            return "needs --usbkbd"
        if verb == "usbtype":
            for c in decode_escapes(rest):
                q, sh = self._char_qcode(c)
                if not q:
                    return f"cannot type {c!r} on a US keyboard"
                self._qkeys(([("shift", True)] if sh else []) + [(q, True)])
                time.sleep(0.03)
                self._qkeys([(q, False)] + ([("shift", False)] if sh else []))
                time.sleep(0.03)
            return None
        name, *mods = rest.strip().split("+")
        if not name and mods:                                 # "usbkey +" / "usbkey ++shift"
            name, mods = "+", mods[1:]
        if len(name) == 1 and not name.isalnum():
            q, sh = self._char_qcode(name)
            if not q:
                return f"unknown key {name!r}"
            name = q
            if sh:
                mods.append("shift")
        else:
            name = name.lower()
        try:
            qm = [self.QMOD[m.lower()] for m in mods]
        except KeyError as e:
            return f"unknown modifier {e}"
        if verb in ("usbkey", "usbkey_down"):
            self._qkeys([(m, True) for m in qm] + [(name, True)])
        if verb == "usbkey":
            time.sleep(0.05)
        if verb in ("usbkey", "usbkey_up"):
            self._qkeys([(name, False)] + [(m, False) for m in reversed(qm)])
        return None

    def finish(self):
        self.stop = True
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(2)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        if self.helper and self.helper.poll() is None:
            self.helper.terminate()
            try:
                self.helper.wait(2)
            except subprocess.TimeoutExpired:
                self.helper.kill()
        if self.args.audio and self.audio_frames:
            with wave.open(self.args.audio, "wb") as w:
                w.setnchannels(self.audio_channels)
                w.setsampwidth(2)
                w.setframerate(self.audio_rate)
                w.writeframes(bytes(self.audio_frames))
            print(f"\n[czrun] audio: {len(self.audio_frames)} bytes -> {self.args.audio}")
            if len(self.audio_parts) > 1:                # one header cannot describe them all
                ends = [p[0] for p in self.audio_parts[1:]] + [len(self.audio_frames)]
                for i, ((start, rate, ch), end) in enumerate(zip(self.audio_parts, ends), 1):
                    part = f"{os.path.splitext(self.args.audio)[0]}.{i}.wav"
                    with wave.open(part, "wb") as w:
                        w.setnchannels(ch)
                        w.setsampwidth(2)
                        w.setframerate(rate)
                        w.writeframes(bytes(self.audio_frames[start:end]))
                    print(f"[czrun] audio part {i}: {rate} Hz x{ch} -> {part}")
        try:
            if self.qmp_path and os.path.exists(self.qmp_path):
                os.remove(self.qmp_path)
            self.words.release()
            self.mm.close()
            os.remove(self.shm)
            os.rmdir(self.tmpdir)
        except OSError:
            pass


def decode_escapes(s):
    """\\n \\t \\b \\e (ESC), plus \\r and \\x3b (';', which cannot appear in scripts).
    Other \\xHH and \\\\ are passed through unchanged (guest `echo -e` tests rely on that);
    use `serialhex` for arbitrary bytes."""
    return (s.replace("\\n", "\n").replace("\\t", "\t").replace("\\b", "\b").replace("\\e", "\x1b")
            .replace("\\r", "\r").replace("\\x3b", ";").replace("\\x3B", ";"))


def run_script(emu, script, timeout):
    try:
        steps = split_script(script)
    except ValueError as e:
        print(f"[czrun] script error: {e}")
        return 1
    mark = 0          # log position at the last input/control command (for waitnew)
    for cmd, rest in steps:
        if cmd in ("type", "key", "key_down", "key_up", "matrix", "matrix_down", "matrix_up", "serial",
                   "serialhex", "pvcon", "battery", "power", "host", "ap_down", "ap_up", "link", "btdev",
                   "usbkey", "usbkey_down", "usbkey_up", "usbtype"):
            with emu.log_lock:
                mark = len(emu.log)
        if cmd in ("wait", "waitnew"):
            if not emu.wait(rest, timeout, mark if cmd == "waitnew" else 0):
                print(f"\n[czrun] TIMEOUT waiting for /{rest}/" + (" (new output)" if cmd == "waitnew" else ""))
                return 1
        elif cmd == "sleep":
            time.sleep(float(rest))
        elif cmd == "type":
            emu.type_text(decode_escapes(rest))
        elif cmd in ("key", "key_down", "key_up"):
            try:
                code, m, ch = parse_key(rest)
            except ValueError as e:
                print(f"\n[czrun] FAIL: {e}")
                return 1
            if cmd == "key":
                emu.key(code, m, ch)
            else:
                down = cmd == "key_down"
                emu.push_event(2, 1 if down else 0, code=code, mods=m, ch=ch if down else 0)
                time.sleep(0.03)
        elif cmd in ("matrix_down", "matrix_up"):
            r, c = (int(x) for x in rest.split())
            emu.push_event(1, 1 if cmd == "matrix_down" else 0, row=r, col=c)
            time.sleep(0.03)
        elif cmd == "matrix":
            r, c = (int(x) for x in rest.split())
            emu.push_event(1, 1, row=r, col=c)
            time.sleep(0.03)
            emu.push_event(1, 0, row=r, col=c)
            time.sleep(0.03)
        elif cmd in ("serial", "serialhex"):
            # write to the guest serial console (QEMU stdio = PL011 UART0), UTF-8
            if cmd == "serial":
                data = decode_escapes(rest).replace("\n", "\r").encode("utf-8")
            else:
                data = bytes.fromhex(rest.replace(" ", ""))
            emu.proc.stdin.write(data)
            emu.proc.stdin.flush()
        elif cmd in ("ap_down", "ap_up", "link", "btdev"):
            # WiFi simulator / link control through czhelper (needs --net)
            if not emu.helper_control(f"{cmd} {rest}", timeout=5):
                return 1
        elif cmd == "pvcon":
            # write to the PV console channel (czpv_console.h2g): lossless guest console input
            data = decode_escapes(rest).replace("\n", "\r").encode("utf-8")
            if not emu.pvcon_write(data, timeout):
                print("\n[czrun] FAIL: PV console ring not accepting input")
                return 1
        elif cmd == "shot":
            changed = emu.screenshot(rest)
            print(f"\n[czrun] screenshot -> {rest} (frame changed: {changed})")
        elif cmd == "hshot":
            parts = rest.split()
            desc = emu.hdmi_screenshot(parts[0], float(parts[1]) if len(parts) > 1 else 0.5)
            print(f"\n[czrun] HDMI screenshot -> {parts[0]} ({desc or 'output off'})")
        elif cmd == "hdmi":
            if not emu.args.hdmi:
                print("\n[czrun] FAIL: hdmi needs --hdmi")
                return 1
            emu.u32(OFF_HEADER + HDR_HDMI_HPD, 1 if rest.strip() == "plug" else 0)
        elif cmd == "expect_fb_changed":
            if emu.u32(OFF_DISPLAY + 16) == emu.last_frame_seq:
                print("\n[czrun] FAIL: frame buffer did not change")
                return 1
        elif cmd == "battery":
            emu.u32(OFF_POWER, int(rest))
        elif cmd == "power":
            emu.u32(OFF_POWER + 12, emu.u32(OFF_POWER + 12) + 1)
        elif cmd == "host":
            r = subprocess.run(rest, shell=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
            out = r.stdout.decode("utf-8", "replace")
            print(f"\n[czrun] host `{rest}` -> exit {r.returncode}\n{out}", end="" if out.endswith("\n") or not out else "\n")
            if r.returncode != 0:
                return 1
        elif cmd == "usb":
            # USB host / PC on the guest's device port (tools/emu/usbhost.py)
            import usbhost
            with emu.log_lock:
                mark = len(emu.log)
            if not usbhost.script_verb(emu, rest, timeout):
                return 1
        elif cmd == "sd":
            try:
                err = emu.sdcard(rest)
            except (OSError, ValueError) as e:
                err = str(e)
            if err:
                print(f"\n[czrun] FAIL: sd {err}")
                return 1
        elif cmd == "mouse":
            try:
                err = emu.mouse(rest)
            except (OSError, ValueError) as e:
                err = str(e)
            if err:
                print(f"\n[czrun] FAIL: mouse {err}")
                return 1
        elif cmd in ("usbkey", "usbkey_down", "usbkey_up", "usbtype"):
            try:
                err = emu.usbkey(cmd, rest)
            except (OSError, ValueError) as e:
                err = str(e)
            if err:
                print(f"\n[czrun] FAIL: {cmd} {err}")
                return 1
        elif cmd == "ir":
            err = emu.ir.script(rest)
            if err:
                print(f"\n[czrun] FAIL: ir {err}")
                return 1
        elif cmd in ("imu", "camera"):
            err = emu.sensors.script(cmd, rest)
            if err:
                print(f"\n[czrun] FAIL: {cmd} {err}")
                return 1
        elif cmd == "quit":
            return 0
        else:
            print(f"[czrun] unknown command: {cmd}")
            return 1
        if "KERNEL PANIC" in emu.log and not emu.args.panic_ok:
            return 2
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-k", "--kernel", default="build/default/kernel8.img")
    ap.add_argument("--sd", help="raw SD card image (FAT32)")
    ap.add_argument("--timeout", type=float, default=15)
    ap.add_argument("--expect", help="regex that must appear in the serial log")
    ap.add_argument("--run", default="", help="inline script")
    ap.add_argument("--script", help="script file")
    ap.add_argument("--audio", help="record guest audio to this WAV file (plus FILE.1.wav, FILE.2.wav, ... "
                    "when the guest changes the format)")
    ap.add_argument("--scale", type=int, default=2, help="screenshot scale factor")
    ap.add_argument("--battery", type=int, default=80)
    ap.add_argument("--no-pv", action="store_true", help="do not announce the PV bridge")
    ap.add_argument("--panic-ok", action="store_true",
                    help="a kernel panic does not end the script or fail the run (tests of the restart after a panic)")
    ap.add_argument("--lite", action="store_true",
                    help="emulate the Cardputer Zero Lite: no IMU, no camera (also CZ_MODEL=lite)")
    ap.add_argument("--hdmi", nargs="?", const="1920x1080", default=None, metavar="WxH",
                    help="emulate a monitor on the HDMI port (default 1920x1080); `hshot` saves its picture")
    ap.add_argument("--hdmi-unplugged", action="store_true", help="--hdmi, but the cable is out at boot")
    ap.add_argument("--mouse", nargs="?", const="tablet", default=None, metavar="rel|tablet[@PORT]",
                    help="a USB mouse (rel) or tablet on the USB host port (default tablet@1); `mouse` drives it")
    ap.add_argument("--usbkbd", nargs="?", const="1", default=None, metavar="PORT",
                    help="a USB keyboard (QEMU usb-kbd) on the USB host port (default 1); `usbkey` / `usbtype` "
                         "drive it")
    ap.add_argument("--quiet", action="store_true")
    ap.add_argument("--gdb", action="store_true", help="wait for gdb on :1234")
    ap.add_argument("--qemu", default="qemu-system-aarch64")
    ap.add_argument("--qemu-arg", action="append", default=[])
    ap.add_argument("--linger", type=float, default=0.5, help="seconds to keep running after the script")
    ap.add_argument("--mic", metavar="FILE", help="WAV file the simulated microphones hear, looped (default: a "
                    "440 Hz tone, 1000 Hz on the headset)")
    ap.add_argument("--headphones", action="store_true", help="headphones (a headset) are plugged in")
    ap.add_argument("--audio-fast", action="store_true",
                    help="drain the audio ring immediately instead of at the real-time rate")
    ap.add_argument("--net", action="store_true",
                    help="run emu/build/czhelper: libslirp NAT + simulated WiFi + BT controller")
    ap.add_argument("--hostfwd", action="append", default=[],
                    help="extra host forward for --net, QEMU syntax: tcp:8080-:80, udp:127.0.0.1:5353-:53")
    ap.add_argument("--ssh-port", type=int, default=2222, help="host port forwarded to guest :22 (0 = none)")
    ap.add_argument("--net-link-up", action="store_true", help="network link up from boot (no WiFi connect)")
    ap.add_argument("--trace-net", action="store_true", help="log every frame (ARP/DHCP/DNS/TCP...)")
    ap.add_argument("--helper", help="path to czhelper (default emu/build/czhelper, built on demand)")
    ap.add_argument("--fw", action="store_true",
                    help="emulate the boot firmware (tools/emu/czfw.py): pick the kernel from the --sd card "
                         "(config.txt + os.txt, tryboot.txt after a tryboot reboot) at every (re)boot; -k is ignored")
    ap.add_argument("--fw-no-tryboot", action="store_true", help="--fw: firmware without tryboot (flag ignored)")
    ap.add_argument("--fw-wdog", type=float, default=15.0,
                    help="--fw: a trial (tryboot) boot whose PV heartbeat stalls this long is reset (watchdog)")
    args = ap.parse_args()
    if os.environ.get("CZ_MODEL", "").lower() == "lite":
        args.lite = True
    if (args.hostfwd or args.net_link_up or args.trace_net) and not args.no_pv:
        args.net = True

    emu = Emu(args)
    if args.fw:
        import czfw                     # boot firmware emulation (A/B slots, tryboot)
        czfw.attach(emu, ignore_tryboot=args.fw_no_tryboot, wdog_s=args.fw_wdog)
    try:
        emu.start()
    except (RuntimeError, OSError, subprocess.CalledProcessError) as ex:
        print(f"[czrun] {ex}")
        emu.finish()
        return 1
    except BaseException:
        emu.finish()
        raise
    rc = 0
    try:
        script = args.run
        if args.script:
            with open(args.script) as f:
                script += "\n" + f.read()
        if args.expect:
            script = f"wait {args.expect}\n" + script
        if script.strip():
            rc = run_script(emu, script, args.timeout)
            time.sleep(args.linger)
        else:
            t0 = time.time()
            while time.time() - t0 < args.timeout and emu.proc.poll() is None:
                if not args.no_pv and emu.guest_state() == 4:        # CZPV_STATE_POWEROFF
                    time.sleep(0.3)                                   # let "System halted" print
                    print("\n[czrun] guest powered off")
                    break
                time.sleep(0.1)
        if ("KERNEL PANIC" in emu.log or "CPU EXCEPTION" in emu.log) and not args.panic_ok:
            rc = 2
    except KeyboardInterrupt:
        pass
    finally:
        emu.finish()
    print(f"\n[czrun] exit {rc}")
    return rc


class Terminated(Exception):
    pass


def _on_term(signum, frame):
    raise Terminated(signum)


if __name__ == "__main__":
    import signal
    for _sig in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(_sig, _on_term)          # run the normal cleanup (QEMU, czhelper)
    try:
        sys.exit(main())
    except Terminated as t:
        print(f"\n[czrun] terminated by signal {t.args[0]}")
        sys.exit(128 + t.args[0])
