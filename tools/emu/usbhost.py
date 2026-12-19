#!/usr/bin/env python3
"""USB host ("the PC") for the CardputerOS paravirtual USB device port.

The guest kernel is a USB mass-storage device (services/usb over
drivers/pv/pv_udc.c); this module plays the PC on the other end of the two
message rings in the PV window (struct czpv_usb, include/cz/pv.h; protocol in
docs/modules/usb.md): plug the cable, enumerate and validate every
descriptor, SET_CONFIGURATION, then talk Bulk-Only Transport / SCSI like an OS
driver (INQUIRY, READ CAPACITY, READ/WRITE(10), SYNCHRONIZE CACHE, eject...).

"PC" helpers work on the FAT partition of the exported disk the way a PC
does, with mtools doing the filesystem work: the boot sector, FATs and every
directory are read over USB into a sparse local image of the partition,
mcopy runs on that image, and only the sectors that changed (plus the
clusters newly allocated) are written back with WRITE(10), then SYNCHRONIZE
CACHE.

Used by tools/emu/czrun.py (`usb ...` script verbs) and the integration tests:
    host = UsbHost(mm)            # mm = mmap of the PV window
    host.connect()                # cable in, enumerate, configure, probe the disk
    host.pc_copy("update.cpu", "/update/update.cpu")
    host.eject(); host.disconnect()

Command line: the PC for a running emulator (GUI emulator / czhelper --launch,
which register their shared RAM file in $TMPDIR/czemu-instances, or any RAM
file with --shm PATH):
    python3 tools/emu/usbhost.py [--shm auto|PATH] [--pid PID] COMMAND
      list                       running emulators
      info                       emulator + device port state (no bus traffic)
      copy HOSTFILE DEST         plug in, enumerate, copy like a PC, sync, eject, unplug
      read PATH HOSTFILE         plug in, copy a file from the card (stays plugged in)
      ls [PATH] | eject | disconnect
On the emulator: USB app -> Connect to PC (or `usb drive` in the terminal) first.
Only one USB host may drive the rings: the CLI and czrun's `usb` verbs take an
exclusive flock() on the RAM file (a second host fails with "busy").
stdlib + mtools only.
"""
import errno
import fcntl
import glob
import mmap
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time

OFF_HEADER = 0x0
OFF_USB = 0x9000
OFF_H2G, OFF_G2H = 0x280000, 0x2A0000
RING_BYTES = 0x20000
F_USB = 1 << 8
MAX_PAYLOAD = 0x8000
ALIGN = 16
# struct czpv_usb
U_VBUS, U_PULLUP, U_SESSION, U_ADDRESS, U_CONFIGURED = 0, 4, 8, 12, 16
U_H2G, U_G2H = 32, 48                     # struct czpv_byte_ring {head, tail, size, pad}
# messages
H_RESET, H_DISCONNECT, H_SUSPEND, H_RESUME, H_SETUP, H_OUT, H_IN, H_IN_CANCEL = range(1, 9)
G_CTRL_DONE, G_OUT_READY, G_OUT_FLUSH, G_OUT_ACK, G_IN_DATA, G_HALT = range(0x81, 0x87)
F_END, F_STALL, F_CANCELLED, F_BABBLE = 1, 2, 4, 8
SPEED_FULL, SPEED_HIGH = 2, 3
SPEED_NAMES = {SPEED_FULL: "full speed", SPEED_HIGH: "high speed"}

VID, PID = 0x1209, 0x0001
CBW_SIG, CSW_SIG = 0x43425355, 0x53425355
MAX_XFER_BLOCKS = 256                     # 128 KiB per READ/WRITE(10), like a desktop OS
MT_ENV = dict(os.environ, MTOOLS_SKIP_CHECK="1", MTOOLS_NO_VFAT="0", MTOOLS_LOWER_CASE="0")
if "LC_ALL" not in MT_ENV:
    MT_ENV["LC_ALL"] = "en_US.UTF-8"


def pv_init(mm):
    """Host side setup before QEMU starts (czrun): ring geometry + CZPV_F_USB."""
    struct.pack_into("<I", mm, OFF_USB + U_H2G + 8, RING_BYTES)
    struct.pack_into("<I", mm, OFF_USB + U_G2H + 8, RING_BYTES)
    feats = struct.unpack_from("<I", mm, OFF_HEADER + 8)[0]
    struct.pack_into("<I", mm, OFF_HEADER + 8, feats | F_USB)


class UsbError(Exception):
    pass


class Stall(UsbError):
    def __init__(self, msg="STALL", data=b""):
        super().__init__(msg)
        self.data = data


class Timeout(UsbError):
    pass


class NotConnected(UsbError):
    pass


class ScsiError(UsbError):
    def __init__(self, op, key, asc, ascq):
        super().__init__(f"SCSI {op:#04x} failed: sense {key:x}/{asc:02x}/{ascq:02x} ({sense_text(key, asc, ascq)})")
        self.op, self.key, self.asc, self.ascq = op, key, asc, ascq


def sense_text(key, asc, ascq):
    names = {(0x2, 0x3A): "medium not present", (0x3, 0x11): "unrecovered read error",
             (0x3, 0x0C): "write error", (0x5, 0x20): "invalid command", (0x5, 0x21): "LBA out of range",
             (0x5, 0x24): "invalid field in CDB", (0x5, 0x53): "medium removal prevented",
             (0x7, 0x27): "write protected", (0x6, 0x28): "medium changed", (0x6, 0x29): "reset"}
    return names.get((key, asc), "?")


def _a16(n):
    return (n + ALIGN - 1) & ~(ALIGN - 1)


class UsbHost:
    """One USB host port with the guest device behind it."""

    def __init__(self, mm, log=None, poll_s=0.0001):
        self.mm = mm
        self.log = log or (lambda s: None)
        self.poll_s = poll_s
        self._fence_lock = threading.Lock()
        self._tag = 0
        self.session = None
        self.speed = SPEED_HIGH
        self.enumerated = False
        self.info = {}
        self.ep_in, self.ep_out, self.mps = 0x81, 0x01, 512
        self.blocks, self.block_size = 0, 512
        self.stats = dict(read_bytes=0, read_s=0.0, write_bytes=0, write_s=0.0, commands=0)
        self._reset_state()

    # ---------------------------------------------------------------- rings
    def _u32(self, off, val=None):
        if val is None:
            return struct.unpack_from("<I", self.mm, off)[0]
        struct.pack_into("<I", self.mm, off, val & 0xFFFFFFFF)

    def _fence(self):
        # lock acquire/release = full barrier on the host CPU (ring payload
        # before the head update, head read before the payload)
        with self._fence_lock:
            pass

    def _reset_state(self):
        self.ctrl = {}
        self.credits = {}            # ep -> [[tag, room], ...] oldest first
        self.acks = {}               # ep -> [(tag, accepted, flags), ...]
        self.in_data = {}            # tag -> [bytearray, end_flags or None]
        self.halted = {}

    def _ring_copy_in(self, data_off, size, pos, data):
        off = pos % size
        first = min(len(data), size - off)
        self.mm[data_off + off: data_off + off + first] = data[:first]
        if first < len(data):
            self.mm[data_off: data_off + len(data) - first] = data[first:]

    def _ring_copy_out(self, data_off, size, pos, n):
        off = pos % size
        first = min(n, size - off)
        out = self.mm[data_off + off: data_off + off + first]
        if first < n:
            out += self.mm[data_off: data_off + n - first]
        return out

    def pullup(self):
        return self._u32(OFF_USB + U_PULLUP) != 0

    def _send(self, typ, ep=0, flags=0, tag=0, arg=0, payload=b"", timeout=5.0):
        r = OFF_USB + U_H2G
        total = ALIGN + _a16(len(payload))
        t0 = time.monotonic()
        while True:
            head, tail, size = self._u32(r), self._u32(r + 4), self._u32(r + 8) or RING_BYTES
            used = (head - tail) & 0xFFFFFFFF
            if used <= size and size - used >= total:
                break
            if not self.pullup():
                raise NotConnected("device soft-disconnected")
            if time.monotonic() - t0 > timeout:
                raise Timeout("host->guest ring full (guest not polling?)")
            self._poll()
            time.sleep(self.poll_s)
        msg = struct.pack("<BBHIII", typ, ep, flags, len(payload), tag, arg) + payload
        self._ring_copy_in(OFF_H2G, size, head, msg)
        self._fence()
        self._u32(r, head + total)

    def _poll(self):
        """Read every guest message. Returns the number handled."""
        r = OFF_USB + U_G2H
        n = 0
        while True:
            head, tail, size = self._u32(r), self._u32(r + 4), self._u32(r + 8) or RING_BYTES
            used = (head - tail) & 0xFFFFFFFF
            if used < ALIGN or used > size:
                return n
            self._fence()
            typ, ep, flags, ln, tag, arg = struct.unpack("<BBHIII", self._ring_copy_out(OFF_G2H, size, tail, ALIGN))
            total = ALIGN + _a16(ln)
            if ln > MAX_PAYLOAD + 64 or total > used:
                raise UsbError(f"corrupt guest message type {typ:#x} len {ln}")
            payload = self._ring_copy_out(OFF_G2H, size, tail + ALIGN, ln) if ln else b""
            self._fence()
            self._u32(r + 4, tail + total)
            self._dispatch(typ, ep, flags, tag, arg, payload)
            n += 1

    def _dispatch(self, typ, ep, flags, tag, arg, payload):
        if typ == G_CTRL_DONE:
            self.ctrl[tag] = (arg, payload)
        elif typ == G_OUT_READY:
            self.credits.setdefault(ep & 0x7F, []).append([tag, arg])
        elif typ == G_OUT_FLUSH:
            self.credits[ep & 0x7F] = []
        elif typ == G_OUT_ACK:
            self.acks.setdefault(ep & 0x7F, []).append((tag, arg, flags))
        elif typ == G_IN_DATA:
            st = self.in_data.get(tag)
            if st is not None and st[1] is None:
                st[0] += payload
                if flags & F_END:
                    st[1] = flags
        elif typ == G_HALT:
            self.halted[ep] = bool(arg)

    def _wait(self, cond, timeout, what):
        t0 = time.monotonic()
        while True:
            got = self._poll()
            if cond():
                return
            if not self.pullup():
                raise NotConnected(f"device disconnected while waiting for {what}")
            if time.monotonic() - t0 > timeout:
                raise Timeout(f"timeout waiting for {what}")
            if not got:
                time.sleep(self.poll_s)

    def _next_tag(self):
        self._tag = (self._tag + 1) & 0xFFFFFFFF or 1
        return self._tag

    # ----------------------------------------------------------- transfers
    def control(self, bm, req, value=0, index=0, length=0, data=b"", timeout=5.0):
        """Control transfer.  IN: returns up to `length` bytes.  Raises Stall."""
        tag = self._next_tag()
        out = b"" if bm & 0x80 else bytes(data)
        if not bm & 0x80:
            length = len(out)
        self._send(H_SETUP, 0, 0, tag, 0, struct.pack("<BBHHH", bm, req, value, index, length) + out)
        self._wait(lambda: tag in self.ctrl, timeout, f"control {bm:#04x}/{req:#04x}")
        st, payload = self.ctrl.pop(tag)
        if st:
            raise Stall(f"control {bm:#04x}/{req:#04x} wValue {value:#06x} stalled")
        if len(payload) > length:
            raise UsbError("control IN babble")
        return bytes(payload)

    def clear_halt(self, ep):
        self.control(0x02, 0x01, 0, ep)
        self.halted[ep] = False         # the device's G_HALT(0) may still be in flight

    def bulk_out(self, ep, data, timeout=10.0):
        """Send data as packets of maxpacket.  Credit flow: never more than the
        device announced.  Returns bytes accepted; raises Stall."""
        ep &= 0x7F
        data = memoryview(bytes(data))
        n, pos, bursts = len(data), 0, 0
        acks = self.acks.setdefault(ep, [])
        t0 = time.monotonic()
        accepted = 0
        stalled = False
        while pos < n or n == 0 and bursts == 0:
            self._poll()
            while acks and bursts:
                tag, acc, fl = acks.pop(0)
                bursts -= 1
                accepted += acc
                if fl & (F_STALL | F_CANCELLED | F_BABBLE):
                    stalled = True
            if stalled or self.halted.get(ep):
                break
            cr = self.credits.get(ep) or []
            if not cr:
                if not self.pullup():
                    raise NotConnected("device disconnected")
                if time.monotonic() - t0 > timeout:
                    raise Timeout(f"bulk OUT ep {ep:#x}: no buffer from the device (NAK) for {timeout}s")
                time.sleep(self.poll_s)
                continue
            tag, room = cr[0]
            k = min(n - pos, room, MAX_PAYLOAD)
            if k < n - pos:
                k -= k % self.mps            # only the very last packet may be short
                if k == 0:
                    raise UsbError(f"device buffer of {room} bytes is smaller than a packet")
            self._send(H_OUT, ep, 0, tag, 0, bytes(data[pos:pos + k]))
            bursts += 1
            pos += k
            if k == room or k % self.mps or k == 0:
                cr.pop(0)                    # request full, or ended by a short packet
            else:
                cr[0][1] -= k
            t0 = time.monotonic()
        while bursts:
            self._wait(lambda: bool(acks), timeout, "bulk OUT acknowledge")
            tag, acc, fl = acks.pop(0)
            bursts -= 1
            accepted += acc
            if fl & (F_STALL | F_CANCELLED | F_BABBLE):
                stalled = True
        if stalled or self.halted.get(ep):
            raise Stall(f"bulk OUT ep {ep:#x} stalled after {accepted} bytes", b"")
        return accepted

    def bulk_in(self, ep, maxlen, timeout=10.0):
        """One host IN transfer of up to maxlen bytes (ends on a short packet).
        Raises Stall (exc.data = bytes received before the STALL)."""
        tag = self._next_tag()
        st = self.in_data[tag] = [bytearray(), None]
        self._send(H_IN, ep | 0x80, 0, tag, maxlen)
        try:
            self._wait(lambda: st[1] is not None, timeout, f"bulk IN ep {ep:#x}")
        except Timeout:
            self._send(H_IN_CANCEL, ep | 0x80, 0, tag)
            try:
                self._wait(lambda: st[1] is not None, 2.0, "IN cancel")
            finally:
                self.in_data.pop(tag, None)
            raise
        self.in_data.pop(tag, None)
        fl = st[1]
        if fl & F_STALL:
            raise Stall(f"bulk IN ep {ep:#x} stalled", bytes(st[0]))
        if fl & (F_CANCELLED | F_BABBLE):
            raise UsbError(f"bulk IN ep {ep:#x}: {'babble' if fl & F_BABBLE else 'cancelled'}")
        return bytes(st[0])

    # -------------------------------------------------------- bus / setup
    def connect(self, speed=SPEED_HIGH, timeout=10.0, probe=True, function=None):
        """Plug the cable into the PC: wait for the device's pull-up, bus reset,
        enumerate + configure, then probe the disk like an OS.
        function: "msc" (default) or "acm" (USB serial console)."""
        if function:
            self.function = function
        self._u32(OFF_USB + U_VBUS, 1)
        t0 = time.monotonic()
        while not self.pullup():
            if time.monotonic() - t0 > timeout:
                raise NotConnected("device did not connect (pull-up off: is `usbmsc start` running?)")
            time.sleep(0.01)
        self.speed = speed
        self.bus_reset()
        if getattr(self, "function", "msc") == "acm":
            return self.enumerate_acm()
        self.enumerate()
        if probe:
            self.probe()
        return self.info

    def bus_reset(self):
        """Drop stale guest output and reset the bus (device address 0)."""
        g = OFF_USB + U_G2H
        self.session = self._u32(OFF_USB + U_SESSION)
        self._u32(g + 4, self._u32(g))
        self._reset_state()
        self.enumerated = False
        time.sleep(0.01)                      # reset signalling (>= 10 ms)
        self._send(H_RESET, arg=self.speed)

    def disconnect(self):
        """Unplug the cable."""
        self._u32(OFF_USB + U_VBUS, 0)
        if self.pullup():
            try:
                self._send(H_DISCONNECT)
            except UsbError:
                pass
        self._reset_state()
        self.enumerated = False

    def suspend(self, on=True):
        self._send(H_SUSPEND if on else H_RESUME)

    def ensure(self):
        """Re-enumerate if the device restarted (new session) since connect()."""
        if not self.pullup():
            raise NotConnected("device not connected (pull-up off)")
        if not self.enumerated or self._u32(OFF_USB + U_SESSION) != self.session:
            self.connect(self.speed)

    def _string(self, idx):
        d = self.control(0x80, 0x06, 0x0300 | idx, 0x0409, 255)
        if len(d) < 2 or d[0] != len(d) or d[1] != 3:
            raise UsbError(f"bad string descriptor {idx}: {d!r}")
        return d[2:].decode("utf-16-le")

    def enumerate(self):
        """What an OS does after the bus reset; validates every descriptor."""
        def need(cond, msg):
            if not cond:
                raise UsbError("descriptor check failed: " + msg)
        dev = self.control(0x80, 0x06, 0x0100, 0, 64)         # Windows asks 64 bytes first
        need(len(dev) == 18 and dev[0] == 18 and dev[1] == 1, f"device descriptor {dev.hex()}")
        self.control(0x00, 0x05, 7)                            # SET_ADDRESS 7
        need(self._u32(OFF_USB + U_ADDRESS) == 7, "address not taken")
        dev = self.control(0x80, 0x06, 0x0100, 0, 18)
        bcd_usb, cls, sub, proto, mps0, vid, pid, bcd_dev, i_man, i_prod, i_ser, ncfg = \
            struct.unpack("<HBBBBHHHBBBB", dev[2:18])
        need(bcd_usb == 0x0200, f"bcdUSB {bcd_usb:#x}")
        need((cls, sub, proto) == (0, 0, 0), "device class must be per-interface")
        need(mps0 == 64, f"bMaxPacketSize0 {mps0}")
        need((vid, pid) == (VID, PID), f"VID/PID {vid:04x}:{pid:04x}")
        need(ncfg == 1 and i_man and i_prod and i_ser, "string indexes / configurations")
        head = self.control(0x80, 0x06, 0x0200, 0, 9)
        need(len(head) == 9 and head[1] == 2, "config header")
        total = struct.unpack_from("<H", head, 2)[0]
        cfg = self.control(0x80, 0x06, 0x0200, 0, total)
        eps = self._parse_config(cfg, 2, need)
        want_mps = 512 if self.speed == SPEED_HIGH else 64
        need(all(m == want_mps for m in eps.values()), f"bulk maxpacket {eps} at {SPEED_NAMES[self.speed]}")
        need(len(eps) == 2 and any(e & 0x80 for e in eps) and any(not e & 0x80 for e in eps), f"endpoints {eps}")
        langs = self.control(0x80, 0x06, 0x0300, 0, 255)
        need(len(langs) >= 4 and struct.unpack_from("<H", langs, 2)[0] == 0x0409, "language ids")
        man, prod, serial = self._string(i_man), self._string(i_prod), self._string(i_ser)
        need(len(serial) >= 12 and all(c in "0123456789ABCDEF" for c in serial),
             f"serial '{serial}' (mass storage: >= 12 hex digits)")
        qual = self.control(0x80, 0x06, 0x0600, 0, 10)
        need(len(qual) == 10 and qual[1] == 6 and struct.unpack_from("<H", qual, 2)[0] == 0x0200 and qual[8] == 1,
             f"device qualifier {qual.hex()}")
        other = self.control(0x80, 0x06, 0x0700, 0, 255)
        oeps = self._parse_config(other, 7, need)
        need(all(m == (64 if self.speed == SPEED_HIGH else 512) for m in oeps.values()), f"other-speed eps {oeps}")
        st = self.control(0x80, 0x00, 0, 0, 2)
        need(st == b"\x01\x00", f"GET_STATUS {st.hex()} (self-powered expected)")
        self.control(0x00, 0x09, 1)                            # SET_CONFIGURATION 1
        need(self.control(0x80, 0x08, 0, 0, 1) == b"\x01", "GET_CONFIGURATION")
        need(self.control(0x81, 0x0A, 0, 0, 1) == b"\x00", "GET_INTERFACE")
        maxlun = self.control(0xA1, 0xFE, 0, 0, 1)
        need(maxlun == b"\x00", f"Get Max LUN {maxlun.hex()}")
        self.ep_in = next(e for e in eps if e & 0x80)
        self.ep_out = next(e for e in eps if not e & 0x80)
        self.mps = want_mps
        self.enumerated = True
        self.session = self._u32(OFF_USB + U_SESSION)
        self.info = dict(vid=vid, pid=pid, bcd_device=bcd_dev, manufacturer=man, product=prod, serial=serial,
                         speed=SPEED_NAMES[self.speed], ep_in=self.ep_in, ep_out=self.ep_out, maxpacket=want_mps,
                         self_powered=True, max_power_ma=cfg[8] * 2)
        self.log(f"usb: enumerated {vid:04x}:{pid:04x} '{man}' '{prod}' serial {serial}, "
                 f"{SPEED_NAMES[self.speed]}, bulk {self.ep_in:#04x}/{self.ep_out:#04x} x {want_mps}")
        return self.info

    # ------------------------------------------------------- CDC ACM
    def enumerate_acm(self):
        """Enumerate the USB serial console (services/usb/acm.c) like an OS
        CDC ACM driver: device class 2, communication interface 0 (ACM,
        interrupt IN), data interface 1 (bulk IN + OUT)."""
        def need(cond, msg):
            if not cond:
                raise UsbError("descriptor check failed: " + msg)
        dev = self.control(0x80, 0x06, 0x0100, 0, 64)
        need(len(dev) == 18 and dev[0] == 18 and dev[1] == 1, f"device descriptor {dev.hex()}")
        self.control(0x00, 0x05, 7)
        dev = self.control(0x80, 0x06, 0x0100, 0, 18)
        bcd_usb, cls, sub_, proto, mps0, vid, pid, bcd_dev, i_man, i_prod, i_ser, ncfg = \
            struct.unpack("<HBBBBHHHBBBB", dev[2:18])
        need(cls == 2, f"device class {cls} (CDC expected)")
        need((vid, pid) == (VID, PID), f"VID/PID {vid:04x}:{pid:04x}")
        head = self.control(0x80, 0x06, 0x0200, 0, 9)
        total = struct.unpack_from("<H", head, 2)[0]
        cfg = self.control(0x80, 0x06, 0x0200, 0, total)
        need(len(cfg) == total and cfg[4] == 2, f"configuration: {cfg[4]} interfaces (2 expected)")
        pos, ifaces, eps, cur = cfg[0], [], {}, None
        funcs = []
        while pos + 2 <= len(cfg):
            ln, t = cfg[pos], cfg[pos + 1]
            need(ln >= 2 and pos + ln <= len(cfg), "descriptor length")
            if t == 4:
                cur = tuple(cfg[pos + 5:pos + 8])
                ifaces.append((cfg[pos + 2], cur))
            elif t == 0x24:
                funcs.append(cfg[pos + 2])
            elif t == 5:
                eps[cfg[pos + 2]] = (cfg[pos + 3], struct.unpack_from("<H", cfg, pos + 4)[0], cur)
            pos += ln
        need(ifaces == [(0, (2, 2, 1)), (1, (0x0A, 0, 0))], f"interfaces {ifaces}")
        need(sorted(funcs) == [0, 1, 2, 6], f"CDC functional descriptors {funcs}")
        want_mps = 512 if self.speed == SPEED_HIGH else 64
        need(eps.get(0x81, (0, 0))[:2] == (2, want_mps) and eps.get(0x01, (0, 0))[:2] == (2, want_mps),
             f"bulk endpoints {eps}")
        need(eps.get(0x82, (0,))[0] == 3, f"notification endpoint {eps}")
        man, prod, serial = self._string(i_man), self._string(i_prod), self._string(i_ser)
        self.control(0x00, 0x09, 1)
        need(self.control(0x80, 0x08, 0, 0, 1) == b"\x01", "GET_CONFIGURATION")
        self.ep_in, self.ep_out, self.mps = 0x81, 0x01, want_mps
        self.enumerated = True
        self.session = self._u32(OFF_USB + U_SESSION)
        self.info = dict(vid=vid, pid=pid, manufacturer=man, product=prod, serial=serial,
                         speed=SPEED_NAMES[self.speed], function="acm")
        self.log(f"usb: enumerated serial console {vid:04x}:{pid:04x} '{prod}' serial {serial}, "
                 f"{SPEED_NAMES[self.speed]}")
        return self.info

    def acm_open(self, baud=115200):
        """What opening the port does: line coding, then DTR + RTS."""
        self.control(0x21, 0x20, 0, 0, data=struct.pack("<IBBB", baud, 0, 0, 8))
        lc = self.control(0xA1, 0x21, 0, 0, 7)
        if struct.unpack_from("<I", lc)[0] != baud:
            raise UsbError(f"GET_LINE_CODING {lc.hex()}")
        self.control(0x21, 0x22, 3, 0)

    def acm_close(self):
        self.control(0x21, 0x22, 0, 0)

    def acm_write(self, data, timeout=10.0):
        return self.bulk_out(self.ep_out, data, timeout)

    def acm_read(self, timeout=0.05, maxlen=4096):
        """Bytes the device sent, b"" if none within timeout."""
        try:
            return self.bulk_in(self.ep_in, maxlen, timeout)
        except Timeout:
            return b""

    @staticmethod
    def _parse_config(cfg, dtype, need):
        need(len(cfg) >= 9 and cfg[1] == dtype, f"configuration type {dtype}")
        total, nif, val, _, attr, power = struct.unpack_from("<HBBBBB", cfg, 2)
        need(total == len(cfg) and nif == 1 and val == 1, "configuration header")
        need(attr & 0x80 and attr & 0x40, f"bmAttributes {attr:#x} (self-powered)")
        pos, eps, iface = cfg[0], {}, None
        while pos + 2 <= len(cfg):
            ln, t = cfg[pos], cfg[pos + 1]
            need(ln >= 2 and pos + ln <= len(cfg), "descriptor length")
            if t == 4:
                iface = cfg[pos:pos + ln]
                need(ln == 9 and iface[4] == 2 and tuple(iface[5:8]) == (0x08, 0x06, 0x50),
                     f"interface {iface.hex()} (mass storage / SCSI / bulk-only)")
            elif t == 5:
                need(ln == 7 and cfg[pos + 3] == 2, "bulk endpoint")
                eps[cfg[pos + 2]] = struct.unpack_from("<H", cfg, pos + 4)[0]
            pos += ln
        need(iface is not None, "no interface")
        return eps

    # ------------------------------------------------------------- BOT
    def reset_recovery(self):
        self.control(0x21, 0xFF, 0, 0)
        self.clear_halt(self.ep_in)
        self.clear_halt(self.ep_out)

    def bot(self, cdb, data_in=0, data_out=None, timeout=20.0):
        """One Bulk-Only command.  Returns (status, residue, data)."""
        self.ensure()
        tag = self._next_tag()
        out = bytes(data_out) if data_out is not None else b""
        dlen = data_in if data_in else len(out)
        cbw = struct.pack("<IIIBBB", CBW_SIG, tag, dlen, 0x80 if data_in else 0, 0, len(cdb)) + \
            bytes(cdb).ljust(16, b"\0")
        self.stats["commands"] += 1
        try:
            self.bulk_out(self.ep_out, cbw, timeout)
        except Stall:
            self.reset_recovery()
            raise UsbError(f"CBW for {cdb[0]:#04x} stalled")
        data = b""
        try:
            if data_in:
                data = self.bulk_in(self.ep_in, data_in, timeout)
            elif out:
                self.bulk_out(self.ep_out, out, timeout)
        except Stall as s:
            data = s.data
            self.clear_halt(self.ep_in if data_in else self.ep_out)
        try:
            csw = self.bulk_in(self.ep_in, 13, timeout)
        except Stall:
            self.clear_halt(self.ep_in)
            csw = self.bulk_in(self.ep_in, 13, timeout)
        if len(csw) != 13:
            self.reset_recovery()
            raise UsbError(f"bad CSW length {len(csw)}")
        sig, ctag, residue, status = struct.unpack("<IIIB", csw)
        if sig != CSW_SIG or ctag != tag or status > 2 or residue > dlen:
            self.reset_recovery()
            raise UsbError(f"invalid CSW {csw.hex()}")
        if status == 2:
            self.reset_recovery()
            raise UsbError(f"phase error on command {cdb[0]:#04x}")
        return status, residue, data

    def scsi(self, cdb, data_in=0, data_out=None, timeout=20.0):
        st, residue, data = self.bot(cdb, data_in, data_out, timeout)
        if st:
            key, asc, ascq = self.request_sense()
            raise ScsiError(cdb[0], key, asc, ascq)
        return data, residue

    def request_sense(self):
        _, _, d = self.bot(bytes([0x03, 0, 0, 0, 18, 0]), 18)
        if len(d) < 14:
            raise UsbError("short sense data")
        return d[2] & 15, d[12], d[13]

    def inquiry(self):
        d, _ = self.scsi(bytes([0x12, 0, 0, 0, 36, 0]), 36)
        return dict(type=d[0] & 0x1F, removable=bool(d[1] & 0x80), vendor=d[8:16].decode().strip(),
                    product=d[16:32].decode().strip(), revision=d[32:36].decode().strip())

    def test_unit_ready(self):
        st, _, _ = self.bot(bytes(6))
        if st:
            return self.request_sense()
        return None

    def read_capacity(self):
        d, _ = self.scsi(bytes([0x25] + [0] * 9), 8)
        last, bs = struct.unpack(">II", d)
        self.blocks, self.block_size = last + 1, bs
        return last + 1, bs

    def mode_sense_wp(self):
        d, _ = self.scsi(bytes([0x1A, 0, 0x3F, 0, 0xC0, 0]), 0xC0)
        return bool(d[2] & 0x80)

    def probe(self):
        """The commands an OS sends before mounting."""
        inq = self.inquiry()
        for _ in range(5):
            if self.test_unit_ready() is None:
                break
            time.sleep(0.05)
        blocks, bs = self.read_capacity()
        wp = self.mode_sense_wp()
        try:
            self.scsi(bytes([0x23, 0, 0, 0, 0, 0, 0, 0, 0xFC, 0]), 0xFC)      # Windows
        except ScsiError:
            pass
        mbr = self.read(0, 1)
        self.info.update(inquiry=inq, blocks=blocks, block_size=bs, write_protected=wp,
                         mbr_signature=mbr[510:512] == b"\x55\xaa")
        self.log(f"usb: disk '{inq['vendor']} {inq['product']} {inq['revision']}' {blocks} x {bs} "
                 f"({blocks * bs / 1048576:.1f} MiB){' read-only' if wp else ''}")
        return self.info

    def read(self, lba, count):
        out = bytearray()
        t0 = time.monotonic()
        while count:
            n = min(count, MAX_XFER_BLOCKS)
            d, _ = self.scsi(struct.pack(">BBIBHB", 0x28, 0, lba, 0, n, 0), n * 512)
            if len(d) != n * 512:
                raise UsbError(f"short read at {lba}: {len(d)} bytes")
            out += d
            lba += n
            count -= n
        self.stats["read_bytes"] += len(out)
        self.stats["read_s"] += time.monotonic() - t0
        return bytes(out)

    def write(self, lba, data):
        if len(data) % 512:
            raise ValueError("write: whole sectors only")
        t0 = time.monotonic()
        view = memoryview(data)
        pos = 0
        while pos < len(data):
            n = min((len(data) - pos) // 512, MAX_XFER_BLOCKS)
            self.scsi(struct.pack(">BBIBHB", 0x2A, 0, lba, 0, n, 0), data_out=view[pos:pos + n * 512])
            pos += n * 512
            lba += n
        self.stats["write_bytes"] += len(data)
        self.stats["write_s"] += time.monotonic() - t0

    def sync(self):
        self.scsi(bytes([0x35] + [0] * 9))

    def prevent(self, on):
        self.scsi(bytes([0x1E, 0, 0, 0, 1 if on else 0, 0]))

    def eject(self):
        """What `eject` (Linux) / Finder (macOS) send: ALLOW MEDIUM REMOVAL +
        START STOP UNIT with LoEj=1, Start=0 (SYNCHRONIZE CACHE first)."""
        self.sync()
        self.prevent(False)
        self.scsi(bytes([0x1B, 0, 0, 0, 0x02, 0]))

    # ---------------------------------------------------------- PC side
    def partition(self):
        """(first LBA, sectors) of the FAT volume: MBR partition 1, else the whole disk."""
        mbr = self.read(0, 1)
        if not self.blocks:
            self.read_capacity()
        if mbr[510:512] == b"\x55\xaa" and mbr[0x1C2] in (0x01, 0x04, 0x06, 0x0B, 0x0C, 0x0E):
            start, n = struct.unpack_from("<II", mbr, 0x1C6)
            return start, n
        return 0, self.blocks

    def pc_copy(self, hostfile, dest):
        """Copy a host file onto the disk's FAT filesystem like a PC would.
        Returns a dict with sizes and timings."""
        with FatView(self) as fv:
            parts = [p for p in dest.strip("/").split("/") if p]
            for i in range(1, len(parts)):
                d = "::/" + "/".join(parts[:i])
                if subprocess.run(["mdir", "-i", fv.img, "-b", d], stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL, env=MT_ENV).returncode != 0:
                    fv.mtools(["mmd", "-i", fv.img, d])
            target = "::/" + "/".join(parts)
            fv.load_file(target)                      # overwritten clusters must be known
            fv.mtools(["mcopy", "-o", "-i", fv.img, hostfile, target])
            res = fv.write_back()
        self.sync()
        res.update(file_bytes=os.path.getsize(hostfile))
        self.log(f"usb: copied {hostfile} -> {dest}: {res['file_bytes']} bytes, wrote {res['sectors']} sectors "
                 f"in {res['commands']} WRITE(10) ({res['write_mb_s']:.2f} MB/s), metadata read "
                 f"{res['meta_bytes']} bytes ({res['read_mb_s']:.2f} MB/s)")
        return res

    def pc_read(self, path, hostfile):
        """Copy a file from the disk's FAT filesystem to the host."""
        with FatView(self) as fv:
            target = "::/" + path.strip("/")
            if not fv.load_file(target):
                raise UsbError(f"{path}: not found on the disk")
            fv.mtools(["mcopy", "-o", "-n", "-i", fv.img, target, hostfile])
            res = dict(file_bytes=os.path.getsize(hostfile), read_bytes=fv.read_bytes,
                       read_mb_s=fv.read_bytes / max(fv.read_s, 1e-9) / 1e6)
        self.log(f"usb: read {path} -> {hostfile}: {res['file_bytes']} bytes ({res['read_mb_s']:.2f} MB/s)")
        return res

    def pc_list(self, path="/"):
        with FatView(self) as fv:
            r = subprocess.run(["mdir", "-i", fv.img, "-b", "::/" + path.strip("/")], stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE, env=MT_ENV, text=True)
            return [os.path.basename(x.rstrip("/")) for x in r.stdout.splitlines() if x.strip()]

    def pc_delete(self, paths):
        """Delete files on the disk's FAT filesystem like a PC.  Returns the paths deleted."""
        done = []
        with FatView(self) as fv:
            for p in paths:
                target = "::/" + p.strip("/")
                if subprocess.run(["mdel", "-i", fv.img, target], stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL, env=MT_ENV).returncode == 0:
                    done.append(p)
            if done:
                fv.write_back()
        if done:
            self.sync()
            self.log(f"usb: deleted {', '.join(done)}")
        return done


class FatView:
    """Sparse local image of the disk's FAT volume holding everything mtools
    needs to change it: reserved area, FATs, all directories (+ any file
    loaded with load_file).  write_back() sends the differences."""

    def __init__(self, host):
        self.host = host

    def __enter__(self):
        h = self.host
        h.ensure()
        self.tmp = tempfile.mkdtemp(prefix="czusb-")
        self.img = os.path.join(self.tmp, "volume.img")
        self.read_bytes, self.read_s = 0, 0.0
        self.start, self.nsec = h.partition()
        with open(self.img, "wb") as f:
            f.truncate(self.nsec * 512)
        self.known = {}                                   # sector -> original bytes
        bpb = self._read(0, 1)
        (bps, self.spc, reserved, nfats, root_ents, tot16, _, fat16, _, _, _, tot32) = \
            struct.unpack_from("<HBHBHHBHHHII", bpb, 11)
        if bps != 512 or not self.spc or not nfats:
            raise UsbError("no FAT filesystem on the disk (exFAT / NTFS are not supported here)")
        fatsz = fat16 or struct.unpack_from("<I", bpb, 36)[0]
        self.fat_start, self.fatsz, self.nfats = reserved, fatsz, nfats
        root_secs = (root_ents * 32 + 511) // 512
        self.data_start = reserved + nfats * fatsz + root_secs
        total = tot16 or tot32
        self.nclusters = (total - self.data_start) // self.spc
        self.fat32 = self.nclusters >= 65525
        self.fat12 = self.nclusters < 4085
        if self.fat12:
            raise UsbError("FAT12 volumes are not supported by the PC helper")
        self._read(0, self.data_start)                    # reserved area, FATs, FAT16 root dir
        self.fat_before = self._fat(self.known_bytes(self.fat_start, self.fatsz))
        root = struct.unpack_from("<I", bpb, 44)[0] if self.fat32 else None
        self._walk(root, set())
        return self

    def __exit__(self, *exc):
        shutil.rmtree(self.tmp, ignore_errors=True)

    # -- reading
    def _read(self, sector, count):
        t0 = time.monotonic()
        d = self.host.read(self.start + sector, count)
        self.read_s += time.monotonic() - t0
        self.read_bytes += len(d)
        with open(self.img, "r+b") as f:
            f.seek(sector * 512)
            f.write(d)
        for i in range(count):
            self.known[sector + i] = d[i * 512:(i + 1) * 512]
        return d

    def known_bytes(self, sector, count):
        return b"".join(self.known[s] for s in range(sector, sector + count))

    def _fat(self, raw):
        if self.fat32:
            return [v & 0x0FFFFFFF for v in struct.unpack(f"<{len(raw) // 4}I", raw)]
        return list(struct.unpack(f"<{len(raw) // 2}H", raw))

    def _chain(self, c):
        out, eoc = [], 0x0FFFFFF8 if self.fat32 else 0xFFF8
        while 2 <= c < eoc and c < len(self.fat_before) and c not in out and len(out) < 1 << 20:
            out.append(c)
            c = self.fat_before[c]
        return out

    def _read_clusters(self, clusters):
        """Read clusters (coalescing contiguous runs) into the image."""
        todo = sorted(c for c in set(clusters) if self._csec(c) not in self.known)
        i = 0
        while i < len(todo):
            j = i
            while j + 1 < len(todo) and todo[j + 1] == todo[j] + 1 and (j + 2 - i) * self.spc <= MAX_XFER_BLOCKS:
                j += 1
            self._read(self._csec(todo[i]), (j - i + 1) * self.spc)
            i = j + 1

    def _csec(self, c):
        return self.data_start + (c - 2) * self.spc

    def _walk(self, first, seen):
        if first is None:                                  # FAT16 root directory: fixed area
            data = self.known_bytes(self.fat_start + self.nfats * self.fatsz,
                                    self.data_start - self.fat_start - self.nfats * self.fatsz)
        else:
            chain = self._chain(first)
            if not chain or first in seen:
                return
            seen.add(first)
            self._read_clusters(chain)
            data = b"".join(self.known_bytes(self._csec(c), self.spc) for c in chain)
        for off in range(0, len(data), 32):
            e = data[off:off + 32]
            if e[0] == 0:
                break
            attr = e[11]
            if e[0] == 0xE5 or attr == 0x0F or attr & 0x08 or not attr & 0x10 or e[0] == ord("."):
                continue
            c = struct.unpack_from("<H", e, 26)[0] | (struct.unpack_from("<H", e, 20)[0] << 16 if self.fat32 else 0)
            if c >= 2:
                self._walk(c, seen)

    def load_file(self, target):
        """Read a file's clusters (mshowfat tells which).  False if missing."""
        r = subprocess.run(["mshowfat", "-i", self.img, target], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           env=MT_ENV, text=True)
        if r.returncode != 0:
            return False
        clusters = []
        for a, b in re.findall(r"<(\d+)(?:-(\d+))?>", r.stdout):
            clusters += range(int(a), int(b or a) + 1)
        self._read_clusters(clusters)
        return True

    def mtools(self, cmd):
        r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=MT_ENV, text=True)
        if r.returncode != 0:
            raise UsbError(f"{' '.join(cmd[:1])} failed: {r.stdout.strip()[-300:]}")
        return r.stdout

    # -- writing back
    def write_back(self):
        with open(self.img, "rb") as f:
            def sec(s):
                f.seek(s * 512)
                return f.read(512)
            f.seek(self.fat_start * 512)
            fat_after = self._fat(f.read(self.fatsz * 512))
            dirty = set()
            for c in range(2, min(len(fat_after), len(self.fat_before), self.nclusters + 2)):
                if fat_after[c] and not self.fat_before[c]:   # newly allocated cluster
                    dirty.update(range(self._csec(c), self._csec(c) + self.spc))
            for s, old in self.known.items():
                if s not in dirty and sec(s) != old:
                    dirty.add(s)
            runs, cur = [], None
            for s in sorted(dirty):
                if cur and s == cur[0] + cur[1] and cur[1] < MAX_XFER_BLOCKS:
                    cur[1] += 1
                else:
                    cur = [s, 1]
                    runs.append(cur)
            t0 = time.monotonic()
            nbytes = 0
            for s, n in runs:
                f.seek(s * 512)
                data = f.read(n * 512)
                self.host.write(self.start + s, data)
                nbytes += len(data)
            dt = time.monotonic() - t0
        return dict(sectors=len(dirty), commands=len(runs), write_bytes=nbytes, write_s=dt,
                    write_mb_s=nbytes / max(dt, 1e-9) / 1e6, meta_bytes=self.read_bytes,
                    read_mb_s=self.read_bytes / max(self.read_s, 1e-9) / 1e6)


# ------------------------------------------------------------ czrun verbs
def script_verb(emu, rest, timeout=15.0):
    """czrun `usb ...` script command.  Returns True on success."""
    args = rest.split()
    if not args:
        print("\n[czrun] usb: connect [hs|fs] | disconnect | info | copy HOSTFILE PATH | read PATH HOSTFILE "
              "| ls [PATH] | eject | sync | bench [MiB] | dump LBA COUNT HOSTFILE")
        return False
    host = getattr(emu, "usb", None)
    if host is None:
        if getattr(emu, "shm", None):        # one USB host per device port (see host_lock)
            try:
                emu.usb_lock = host_lock(emu.shm)
            except UsbError as e:
                print(f"\n[czrun] FAIL: usb {args[0]}: {e}")
                return False
        host = emu.usb = UsbHost(emu.mm, log=lambda s: print(f"\n[czrun] {s}", flush=True))
    verb, a = args[0], args[1:]
    try:
        if verb == "connect":
            speed = SPEED_FULL if "fs" in a else SPEED_HIGH
            host.connect(speed, timeout=max(timeout, 5.0))
        elif verb == "disconnect":
            host.disconnect()
            print("\n[czrun] usb: cable unplugged")
        elif verb == "info":
            host.ensure()
            if "blocks" not in host.info:
                host.probe()
            for k, v in host.info.items():
                print(f"[czrun] usb: {k} = {v}")
        elif verb == "copy" and len(a) == 2:
            host.pc_copy(a[0], a[1])
        elif verb == "read" and len(a) == 2:
            host.pc_read(a[0], a[1])
        elif verb == "ls":
            print("\n[czrun] usb: " + " ".join(host.pc_list(a[0] if a else "/")))
        elif verb == "eject":
            host.eject()
            print("\n[czrun] usb: medium ejected")
        elif verb == "sync":
            host.sync()
        elif verb == "bench":
            mib = int(a[0]) if a else 8
            if not host.blocks:
                host.read_capacity()
            n = min(mib * 2048, host.blocks)
            t0 = time.monotonic()
            host.read(0, n)
            dt = time.monotonic() - t0
            print(f"\n[czrun] usb: read {n * 512} bytes in {dt:.2f}s = {n * 512 / dt / 1e6:.2f} MB/s")
        elif verb == "dump" and len(a) == 3:
            with open(a[2], "wb") as f:
                f.write(host.read(int(a[0], 0), int(a[1], 0)))
        else:
            print(f"\n[czrun] usb: bad command: usb {rest}")
            return False
        return True
    except (UsbError, OSError, ValueError) as e:
        print(f"\n[czrun] FAIL: usb {verb}: {e}")
        return False


# ------------------------------------------------------------ attach to a running emulator
PV_BASE, PV_SIZE = 0x1B000000, 0x01000000
PV_MAGIC, GUEST_MAGIC = 0x56505A43, 0x54535547
HDR_HOST_FEATURES, HDR_GUEST_MAGIC, HDR_GUEST_FEATURES, HDR_GUEST_STATE = 8, 12, 16, 32
F_FIRMWARE = 1 << 9


def instances_dir():
    """Where emu/core (GUI emulator plugin, czhelper --launch) registers its instances."""
    return os.path.join(os.environ.get("TMPDIR") or "/tmp", "czemu-instances")


def _alive(pid):
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True


def _prune(d):
    """Remove the registry entry of a dead emulator, and its private RAM file
    directory ($TMPDIR/czemu-XXXXXX holding only ram.shm / fw-kernel.img)."""
    try:
        os.remove(d["file"])
    except OSError:
        pass
    shm = d.get("shm", "")
    tmp = os.path.dirname(shm)
    if os.path.basename(shm) == "ram.shm" and os.path.basename(tmp).startswith("czemu-") and \
            os.path.dirname(tmp) == os.path.dirname(instances_dir()):
        try:
            if set(os.listdir(tmp)) <= {"ram.shm", "fw-kernel.img"}:
                for n in os.listdir(tmp):
                    os.remove(os.path.join(tmp, n))
                os.rmdir(tmp)
        except OSError:
            pass


def list_instances():
    """Running emulators, newest first: dicts with pid, shm, offset, sd, kernel, firmware, usb, started.
    Entries of emulators that died without cleaning up are removed."""
    out = []
    for f in glob.glob(os.path.join(instances_dir(), "*.info")):
        try:
            with open(f) as fh:
                d = dict(ln.rstrip("\n").split("=", 1) for ln in fh if "=" in ln)
            d["pid"] = int(d.get("pid", 0))
            d["offset"] = int(d.get("offset", "0"), 0) or PV_BASE
            d["started"] = int(d.get("started", 0))
            d["file"] = f
        except (OSError, ValueError):
            continue
        if d["pid"] > 0 and not _alive(d["pid"]):
            _prune(d)                     # the emulator crashed: its entry (and private RAM dir) is stale
            continue
        if d["pid"] > 0 and os.path.exists(d.get("shm", "")):
            out.append(d)
    out.sort(key=lambda d: (d["started"], os.path.getmtime(d["file"])), reverse=True)
    return out


def resolve(shm="auto", pid=None):
    """(RAM file, PV window offset, registry entry or None) for --shm / --pid."""
    if pid is not None or shm in ("auto", "", None) or str(shm).startswith("pid:"):
        if pid is None and str(shm).startswith("pid:"):
            pid = int(str(shm)[4:])
        inst = list_instances()
        if pid is not None:
            inst = [d for d in inst if d["pid"] == int(pid)]
        if not inst:
            raise UsbError(("no running emulator with pid %s" % pid if pid is not None else "no running emulator")
                           + f" registered in {instances_dir()} (start one with emu/run.sh, or give its RAM file path)")
        return inst[0]["shm"], inst[0]["offset"], inst[0]
    if not os.path.exists(shm):
        raise UsbError(f"{shm}: no such RAM file")
    return shm, PV_BASE, None


def host_lock(shm):
    """Exclusive advisory lock on the RAM file: only one USB host ("PC") may
    drive the device port's rings at a time.  Taken by this CLI for its run and
    by czrun's `usb` verbs for the czrun lifetime.  Returns the open fd."""
    fd = os.open(shm, os.O_RDONLY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError as e:
        os.close(fd)
        if e.errno in (errno.EWOULDBLOCK, errno.EAGAIN, errno.EACCES):
            raise UsbError("busy: another USB host (czrun `usb` verbs or another usbhost.py) "
                           "is attached to this emulator") from None
        raise
    return fd


class Attached:
    """A running emulator's device port, seen from the PC:
        with Attached("auto") as at:  at.wait_device(); at.host.connect(); ..."""

    def __init__(self, shm="auto", pid=None, log=None):
        self.shm, self.offset, self.inst = resolve(shm, pid)
        self.log = log or (lambda s: print(s, flush=True))
        self.lock = None
        self.mm = None

    def __enter__(self):
        self.lock = host_lock(self.shm)
        fd = os.open(self.shm, os.O_RDWR)
        try:
            self.mm = mmap.mmap(fd, PV_SIZE, offset=self.offset)
        finally:
            os.close(fd)
        if self.u32(0) != PV_MAGIC:
            self.close()
            raise UsbError(f"{self.shm}: no CardputerOS PV header (not an emulator RAM file?)")
        self.host = UsbHost(self.mm, log=self.log)
        return self

    def __exit__(self, *exc):
        self.close()

    def close(self):
        if self.mm is not None:
            self.mm.close()
            self.mm = None
        if self.lock is not None:
            os.close(self.lock)
            self.lock = None

    def u32(self, off):
        return struct.unpack_from("<I", self.mm, off)[0]

    def state(self):
        u = OFF_USB
        return dict(host_usb=bool(self.u32(HDR_HOST_FEATURES) & F_USB),
                    firmware=bool(self.u32(HDR_HOST_FEATURES) & F_FIRMWARE),
                    guest_running=self.u32(HDR_GUEST_MAGIC) == GUEST_MAGIC,
                    guest_usb=bool(self.u32(HDR_GUEST_FEATURES) & F_USB),
                    guest_state=self.u32(HDR_GUEST_STATE),
                    vbus=self.u32(u + U_VBUS), pullup=self.u32(u + U_PULLUP), session=self.u32(u + U_SESSION),
                    address=self.u32(u + U_ADDRESS), configured=self.u32(u + U_CONFIGURED))

    def wait_device(self, timeout=60.0):
        """Wait until the guest exports its card (pull-up on): USB app -> Connect to PC."""
        if not self.u32(HDR_HOST_FEATURES) & F_USB:
            raise UsbError("this emulator has no USB device port (CZ_USB=0, or a plugin built before USB support)")
        t0, said = time.monotonic(), False
        while True:
            st = self.state()
            if st["guest_running"] and not st["guest_usb"] and time.monotonic() - t0 > 3:
                raise UsbError("the guest has no USB device controller driver (drivers/pv/pv_udc.c)")
            if st["pullup"]:
                return
            if time.monotonic() - t0 > timeout:
                raise NotConnected(f"the device did not connect within {timeout:g} s: on the emulator open the "
                                   "USB app -> Connect to PC (or run `usb drive` in its terminal)")
            if not said:
                self.log("waiting for the device: on the emulator open the USB app -> Connect to PC "
                         "(or `usb drive` in its terminal)")
                said = True
            time.sleep(0.1)

    def wait_released(self, timeout=5.0):
        """After an eject the device ends its session (pull-up off)."""
        t0 = time.monotonic()
        while self.u32(OFF_USB + U_PULLUP) and time.monotonic() - t0 < timeout:
            time.sleep(0.05)
        return not self.u32(OFF_USB + U_PULLUP)


# ------------------------------------------------------------ command line
def _cli_info(at):
    st = at.state()
    inst = at.inst or {}
    print(f"emulator: pid {inst.get('pid', '?')}, RAM file {at.shm} (PV window at {at.offset:#x})")
    if inst:
        print(f"sd card:  {inst.get('sd') or '(none)'}")
        print(f"firmware: {'emulated (kernel from the SD card, tryboot)' if st['firmware'] else 'off (-k kernel)'}")
    states = ["boot", "running", "idle", "sleep", "poweroff", "reboot", "panic"]
    gs = st["guest_state"]
    print(f"guest:    {'running' if st['guest_running'] else 'not running'}"
          f" (state {states[gs] if gs < len(states) else gs})")
    print(f"usb port: {'yes' if st['host_usb'] else 'NO (CZ_USB=0?)'}; guest driver "
          f"{'yes' if st['guest_usb'] else 'no'}")
    print(f"cable:    {'in (vbus)' if st['vbus'] else 'out'}; device "
          f"{'exported (pull-up on), session %d' % st['session'] if st['pullup'] else 'not exported'}"
          + (f", address {st['address']}, configuration {st['configured']}" if st["pullup"] and st["address"] else ""))
    return 0


def _cli_serial(at, speed, link, log):
    """Bridge the device's CDC ACM port to a pty until interrupted.  Device
    reboots / restarts: wait for the pull-up again and re-enumerate; the
    pty stays the same.  Closing / reopening the pty is not seen by the
    device (DTR stays on while the bridge runs)."""
    import select
    import tty as _tty
    master, slave = os.openpty()
    _tty.setraw(slave)
    name = os.ttyname(slave)
    if link:
        try:
            os.unlink(link)
        except OSError:
            pass
        os.symlink(name, link)
    print(f"pty: {name}", flush=True)
    h = at.host
    pending = b""
    up = False
    try:
        while True:
            if not up:
                try:
                    at.wait_device(3600)
                    h.connect(speed, timeout=10.0, function="acm")
                    h.acm_open()
                    up = True
                    log("serial: connected")
                except (UsbError, OSError) as e:
                    log(f"serial: waiting for the device ({e})")
                    time.sleep(0.5)
                    continue
            try:
                r, _, _ = select.select([master], [], [], 0)
                if r:
                    try:
                        pending += os.read(master, 65536)
                    except OSError:
                        pending = b""
                sent = bool(pending)
                if pending:
                    h.acm_write(pending)
                    pending = b""
                data = h.acm_read(0.002 if sent else 0.02)
                if data:
                    os.write(master, data)
            except (NotConnected, UsbError) as e:
                log(f"serial: device gone ({e}); waiting")
                up = False
                h.disconnect()
                h._u32(OFF_USB + U_VBUS, 1)        # cable stays in
    except KeyboardInterrupt:
        pass
    finally:
        if link:
            try:
                os.unlink(link)
            except OSError:
                pass
        try:
            h.acm_close()
        except Exception:
            pass
    return 0


def main(argv=None):
    import argparse
    ap = argparse.ArgumentParser(
        prog="usbhost.py", formatter_class=argparse.RawDescriptionHelpFormatter,
        description="Play the PC on the USB port of a running CardputerOS emulator "
                    "(GUI emulator: emu/run.sh; headless: czhelper --launch).",
        epilog="On the emulator first open the USB app -> Connect to PC (terminal: usb drive).\n"
               "Example: python3 tools/emu/usbhost.py copy update.czu /update.czu\n"
               f"Emulators register in {instances_dir()}; --shm auto picks the newest.")
    ap.add_argument("--shm", default="auto", help="RAM file of the emulator, 'auto' (newest running "
                    "emulator, default) or pid:N")
    ap.add_argument("--pid", type=int, help="the emulator process with this pid")
    ap.add_argument("--wait", type=float, default=60.0, help="seconds to wait for the device (default 60)")
    ap.add_argument("--fs", action="store_true", help="connect at full speed (default high speed)")
    ap.add_argument("-q", "--quiet", action="store_true")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("list", help="running emulators")
    sub.add_parser("info", help="emulator and device port state (no bus traffic)")
    c = sub.add_parser("copy", help="plug in, copy a host file onto the card like a PC, sync, eject, unplug")
    c.add_argument("hostfile")
    c.add_argument("dest", help="path on the card, e.g. /update.czu")
    c.add_argument("--no-eject", action="store_true", help="stay plugged in (no eject, no unplug)")
    r = sub.add_parser("read", help="plug in and copy a file from the card to the host (stays plugged in)")
    r.add_argument("path")
    r.add_argument("hostfile")
    ls = sub.add_parser("ls", help="list a directory of the card (stays plugged in)")
    ls.add_argument("path", nargs="?", default="/")
    sub.add_parser("eject", help="eject the drive like a PC (the device mounts its card again)")
    sp = sub.add_parser("serial", help="USB serial console: bridge it to a pseudo terminal (prints its path; "
                        "use tools/czterm.py --port PTY); follows device reboots")
    sp.add_argument("--link", help="also create this symlink to the pty")
    sub.add_parser("disconnect", help="unplug the cable")
    a = ap.parse_args(argv)
    log = (lambda s: None) if a.quiet else (lambda s: print(s, flush=True))
    speed = SPEED_FULL if a.fs else SPEED_HIGH

    if a.cmd == "list":
        inst = list_instances()
        for d in inst:
            print(f"pid {d['pid']}: {d['shm']} sd={d.get('sd') or '-'} firmware={d.get('firmware', '0')} "
                  f"usb={d.get('usb', '?')} started {time.strftime('%H:%M:%S', time.localtime(d['started']))}")
        if not inst:
            print(f"no running emulator registered in {instances_dir()}")
        return 0 if inst else 1
    try:
        with Attached(a.shm, a.pid, log=log) as at:
            h = at.host
            if a.cmd == "info":
                return _cli_info(at)
            if a.cmd == "disconnect":
                h.disconnect()
                print("cable unplugged")
                return 0
            if a.cmd == "serial":
                return _cli_serial(at, speed, a.link, log)
            if a.cmd == "copy" and not os.path.isfile(a.hostfile):
                raise UsbError(f"{a.hostfile}: no such file")
            at.wait_device(a.wait)
            info = h.connect(speed, timeout=10.0)
            print(f"connected: {info['manufacturer']} {info['product']} serial {info['serial']}, {info['speed']}, "
                  f"{info['blocks'] * info['block_size'] / 1048576:.1f} MiB")
            if a.cmd == "copy":
                res = h.pc_copy(a.hostfile, a.dest)
                print(f"copied {a.hostfile} -> {a.dest} ({res['file_bytes']} bytes, synced)")
                if a.no_eject:
                    print("not ejecting (--no-eject): the drive stays plugged in")
                    return 0
                h.eject()
                released = at.wait_released()
                h.disconnect()
                print("ejected and unplugged" + ("" if released else " (the device kept its pull-up on)"))
            elif a.cmd == "read":
                res = h.pc_read(a.path, a.hostfile)
                print(f"read {a.path} -> {a.hostfile} ({res['file_bytes']} bytes)")
            elif a.cmd == "ls":
                print("\n".join(h.pc_list(a.path)))
            elif a.cmd == "eject":
                h.eject()
                at.wait_released()
                print("ejected")
            return 0
    except (UsbError, OSError, ValueError) as e:
        print(f"usbhost: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
