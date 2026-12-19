"""USB device port: the SD card as a USB mass-storage drive (services/usb over the PV UDC),
driven by the emulated PC in tools/emu/usbhost.py."""
import os
import re
import struct
import time

from czlib import test, check, Skip, Fail
import mkimage
from test_shell import shell_session

try:
    import usbhost
except ImportError:                     # tools/emu is on sys.path through czlib
    usbhost = None


def _usb_session(ctx, name, sd, start="usbmsc start -f"):
    ctx.require_symbols("cz_usb_msc_start", "cz_udc_register_driver", what="USB gadget")
    ctx.require_cmd("usbmsc")
    if usbhost is None:
        raise Skip("tools/emu/usbhost.py missing")
    g = shell_session(ctx, name, sd=sd)
    try:
        out = g.cmd(start, timeout=10, expect=r"exporting|usbmsc: .*(error|refus|busy|no )")
        check("exporting" in out, f"`{start}` failed: {out[-300:]!r}")
        host = usbhost.UsbHost(g.emu.mm)
        return g, host
    except BaseException:
        g.stop()
        raise


def _hexdump_bytes(out):
    data = bytearray()
    for m in re.finditer(r"^[0-9a-f]{8}  ((?:[0-9a-f]{2} +)+)", out, re.M):
        data += bytes.fromhex(m.group(1).replace(" ", ""))
    return bytes(data)


@test("msc", "usb")
def usb_msc(ctx):
    """`usbmsc start -f` exports the SD card; the PC enumerates it, reads the MBR, copies a 3 MB file
    onto the FAT volume, ejects; after `usbmsc stop` the guest sees the file."""
    sd = ctx.sd_image("usb-msc")
    size = os.path.getsize(sd)
    with open(sd, "rb") as f:
        mbr = f.read(512)
    payload = os.urandom(3 * 1000 * 1000 + 123)
    src = ctx.artifact("usb-payload.bin")
    back = ctx.artifact("usb-readback.bin")
    with open(src, "wb") as f:
        f.write(payload)
    # refuses while /sd is mounted (without -f)
    g = shell_session(ctx, "usb-msc", sd=sd)
    try:
        out = g.cmd("usbmsc start", timeout=8)
        check("exporting" not in out and re.search(r"mounted|-f", out), f"start without -f: {out[-200:]!r}")
        out = g.cmd("usbmsc start -f", timeout=10, expect=r"exporting")
        host = usbhost.UsbHost(g.emu.mm)
        info = host.connect(usbhost.SPEED_HIGH)
        check(info["vid"] == 0x1209 and info["pid"] == 0x0001, f"VID/PID {info}")
        check(info["inquiry"]["vendor"] == "CardptOS" and info["inquiry"]["product"] == "Cardputer Zero"
              and info["inquiry"]["removable"], f"INQUIRY {info['inquiry']}")
        check(info["blocks"] * info["block_size"] == size, f"READ CAPACITY {info['blocks']} x {info['block_size']}"
              f" != image {size}")
        check(not info["write_protected"], "write protected")
        check(host.read(0, 1) == mbr, "LBA 0 over USB differs from the image's MBR")
        out = g.cmd("usbmsc status", timeout=6)
        check("connected" in out and "high speed" in out, f"status while connected: {out[-300:]!r}")
        t0 = time.monotonic()
        host.read(2048, 16 * 2048)                    # 16 MiB from the partition
        rd_mbs = 16 * 1048576 / (time.monotonic() - t0) / 1e6
        cp = host.pc_copy(src, "/usbtest/payload.bin")
        rb = host.pc_read("/usbtest/payload.bin", back)
        with open(back, "rb") as f:
            check(f.read() == payload, "file read back over USB differs")
        check("payload.bin" in host.pc_list("/usbtest"), "file not listed")
        host.eject()
        out = g.cmd("usbmsc status", timeout=6)
        check("ejected" in out, f"status after eject: {out[-300:]!r}")
        check(host.test_unit_ready() == (2, 0x3A, 0), "TEST UNIT READY after eject must say medium not present")
        host.disconnect()
        out = g.cmd("usbmsc stop", timeout=10, expect=r"mounted again|stopped")
        g.wait_quiet(0.5, 3)
        out = g.cmd("stat /sd/usbtest/payload.bin", timeout=8)
        m = re.search(r"Size:\s*(\d+)", out)
        check(m and int(m.group(1)) == len(payload), f"guest stat: {out[-300:]!r}")
        off = 2 * 1000 * 1000 + 7
        out = g.cmd(f"hexdump -s {off} -n 64 /sd/usbtest/payload.bin", timeout=8)
        check(_hexdump_bytes(out) == payload[off:off + 64], f"guest reads different data: {out[-400:]!r}")
        check(g.alive() and not g.faulted(), f"guest died: {g.faulted()}")
    finally:
        g.stop()
    data = mkimage.sd_read(sd, "/usbtest/payload.bin")
    check(data == payload, "file on the image (mtools) differs")
    return (f"enumerated HS, 3 MB copy: write {cp['write_mb_s']:.1f} MB/s ({cp['commands']} WRITE(10)), "
            f"read {rd_mbs:.1f} MB/s raw / {rb['read_mb_s']:.1f} MB/s file; guest + mtools see the file")


@test("msc_bus", "usb")
def usb_msc_bus(ctx):
    """Full speed, read-only export, invalid CBW + reset recovery, cable unplug/replug, deconfigure."""
    sd = ctx.sd_image("usb-bus")
    g, host = _usb_session(ctx, "usb-bus", sd, "usbmsc start -f sd0 ro")
    notes = []
    try:
        info = host.connect(usbhost.SPEED_FULL)
        check(info["maxpacket"] == 64 and info["write_protected"], f"FS / read-only: {info}")
        lba0 = host.read(0, 1)
        try:
            host.write(100, b"\xAA" * 512)
            raise Fail("WRITE(10) succeeded on a read-only export")
        except usbhost.ScsiError as e:
            check((e.key, e.asc) == (7, 0x27), f"write on read-only: {e}")
        # invalid CBW -> both bulk endpoints stall until Bulk-Only Mass Storage Reset
        try:
            host.bulk_out(host.ep_out, b"USBX" + bytes(27))
        except usbhost.Stall:
            pass
        for _ in range(50):
            host._poll()
            if host.halted.get(host.ep_in) and host.halted.get(host.ep_out):
                break
            time.sleep(0.01)
        check(host.halted.get(host.ep_in) and host.halted.get(host.ep_out), "invalid CBW did not stall both pipes")
        host.clear_halt(host.ep_in)
        try:
            host.bulk_in(host.ep_in, 13, timeout=2)
            raise Fail("bulk IN not stalled after CLEAR_FEATURE on a wedged device")
        except usbhost.Stall:
            pass
        host.reset_recovery()
        check(host.test_unit_ready() is None and host.read(0, 1) == lba0, "no recovery after reset recovery")
        notes.append("invalid CBW recovered")
        # unplug / replug at high speed
        host.disconnect()
        out = g.cmd("usbmsc status", timeout=6)
        check("disconnected" in out or "waiting" in out, f"after unplug: {out[-300:]!r}")
        info = host.connect(usbhost.SPEED_HIGH)
        check(info["maxpacket"] == 512 and host.read(0, 1) == lba0, "replug at high speed")
        # host releases the configuration (Linux `udisksctl power-off`) -> ejected
        host.control(0x00, 0x09, 0)
        time.sleep(0.2)
        out = g.cmd("usbmsc status", timeout=6)
        check("ejected" in out, f"SET_CONFIGURATION 0 must count as eject: {out[-300:]!r}")
        host.disconnect()
        out = g.cmd("usbmsc stop", timeout=10, expect=r"mounted again|stopped")
        out = g.cmd("ls /sd", timeout=8)
        check("kernel8.img" in out, f"/sd not mounted again: {out[-300:]!r}")
        check(g.alive() and not g.faulted(), f"guest died: {g.faulted()}")
    finally:
        g.stop()
    return "FS + read-only + wedge/reset + replug + deconfigure OK; " + ", ".join(notes)


def _acm_run(host, line, timeout=10.0):
    """Run one shell line over the USB serial console: (exit status, text)."""
    host.acm_write(f'{line} ; echo -e "\\x23\\x23END $?\\x23\\x23"\r'.encode())
    buf, t0 = b"", time.monotonic()
    while time.monotonic() - t0 < timeout:
        buf += host.acm_read(0.05)
        m = re.search(rb"##END (-?\d+)##", buf)
        if m:
            return int(m.group(1)), re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", buf.decode("utf-8", "replace"))
    raise Fail(f"`{line}` over the USB console: no end marker in {timeout:g} s: {buf[-300:]!r}")


def _acm_wait(host, pattern, timeout=10.0):
    buf, t0 = b"", time.monotonic()
    while time.monotonic() - t0 < timeout:
        buf += host.acm_read(0.05)
        m = re.search(pattern, buf)
        if m:
            return m
    raise Fail(f"USB console: {pattern!r} not seen in {timeout:g} s: {buf[-300:]!r}")


@test("acm", "usb")
def usb_acm(ctx):
    """USB serial console (CDC ACM): `usb console on`; the PC enumerates the port, opens it (DTR) and
    runs commands; `recv` uploads a file (SHA-256 checked); a stuck session is replaced on reopen;
    the USB drive pauses the console and it comes back afterwards; full speed works."""
    ctx.require_symbols("cz_usb_console_start", "cz_udc_register_driver", what="USB serial console")
    if usbhost is None:
        raise Skip("tools/emu/usbhost.py missing")
    import hashlib
    sd = ctx.sd_image("usb-acm")
    g = shell_session(ctx, "usb-acm", sd=sd)
    notes = []
    try:
        out = g.cmd("usb console on", timeout=10, expect=r"console on|usb: ")
        check("serial console on" in out, f"`usb console on`: {out[-300:]!r}")
        host = usbhost.UsbHost(g.emu.mm)
        info = host.connect(usbhost.SPEED_HIGH, function="acm")
        check(info["function"] == "acm" and info["serial"].startswith("CZ"), f"enumeration: {info}")
        host.acm_open()
        st, out = _acm_run(host, "version")
        check(st == 0 and "build:" in out, f"version over USB: {out[-300:]!r}")
        st, out = _acm_run(host, "ls /nonexistent")
        check(st != 0 and "No such file" in out, f"exit status not passed through: {st} {out[-200:]!r}")
        # binary upload: 200 KB of every byte value (CR, LF, Ctrl+C, ESC must pass untouched)
        data = bytes(range(256)) * 800
        sha = hashlib.sha256(data).hexdigest()
        host.acm_write(f"recv /sd/acm-up.bin {len(data)} {sha}\r".encode())
        _acm_wait(host, rb"recv: ready for \d+ bytes")
        t0 = time.monotonic()
        host.acm_write(data, timeout=60)
        _acm_wait(host, b"recv: OK " + sha.encode(), 60)
        notes.append(f"recv {len(data) // 1024} KiB in {time.monotonic() - t0:.1f} s")
        out = g.cmd("stat /sd/acm-up.bin", timeout=6)
        check(f"Size: {len(data)}" in out, f"uploaded file: {out[-200:]!r}")
        # wrong checksum: refused, nothing left behind
        host.acm_write(f"recv /sd/acm-bad.bin 1000 {'0' * 64}\r".encode())
        _acm_wait(host, rb"recv: ready")
        host.acm_write(b"x" * 1000)
        _acm_wait(host, rb"recv: FAILED sha256 mismatch")
        out = g.cmd("ls /sd", timeout=6)
        check("acm-bad" not in out, f"failed upload left a file: {out[-300:]!r}")
        # a session stuck in a command: close the port, reopen -> a fresh shell
        host.acm_write(b"sleep 600\r")
        time.sleep(0.5)
        host.acm_close()
        host.acm_open()
        st, out = _acm_run(host, "usb console")
        check(st == 0 and re.search(r"[2-9] sessions", out), f"no fresh session on reopen: {out[-300:]!r}")
        # the USB drive takes the port; the console comes back after it
        out = g.cmd("usbmsc start -f", timeout=10, expect=r"exporting|usbmsc: ")
        check("exporting" in out, f"usbmsc start: {out[-300:]!r}")
        host.disconnect()
        info = host.connect(usbhost.SPEED_HIGH, function="msc")
        check(info.get("blocks", 0) > 0, f"drive after the console: {info}")
        out = g.cmd("usb status", timeout=6)
        check("console: paused" in out, f"console not paused: {out[-300:]!r}")
        host.disconnect()
        out = g.cmd("usbmsc stop", timeout=10, expect=r"mounted again|stopped")
        info = host.connect(usbhost.SPEED_FULL, function="acm")
        host.acm_open()
        st, out = _acm_run(host, "cat /sd/system/settings.ini")
        check(st == 0 and "usb.console=1" in out.replace(" ", ""), f"after the drive, FS: {out[-300:]!r}")
        notes.append("resumed after the USB drive (full speed)")
        out = g.cmd("usb console off", timeout=10)
        check("console off" in out, f"usb console off: {out[-200:]!r}")
        check(not host.pullup(), "still connected after `usb console off`")
        check(g.alive() and not g.faulted(), f"guest died: {g.faulted()}")
    finally:
        g.stop()
    return "enumerate + commands + exit status + recv + stuck-session reopen + MSC pause/resume OK; " + \
        ", ".join(notes)
