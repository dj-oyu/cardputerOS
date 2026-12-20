"""USB host mode (drivers/usb/dwc2_host.c + drivers/usb/usbh): QEMU's DWC2 is a host
controller, so a QEMU usb-hub with a usb-net behind it stands in for the Cardputer Zero's
internal hub and its SR9900A wired LAN chip (both CDC ECM)."""
import re
import time

from czlib import test, check, Skip, Fail
from test_shell import shell_session

IP_RX = r"\b10\.0\.2\.(1[5-9]|[2-9]\d)\b"


def _qemu_usb():
    """QEMU arguments: slirp + usb-net on port 1 of a hub, like the SR9900A on the board's
    GL852G.  (QEMU puts a hub in front of a lone device on the DWC2's single port anyway.)"""
    return ["-netdev", "user,id=usbnet0",
            "-device", "usb-hub,id=hub0,port=1", "-device", "usb-net,netdev=usbnet0,port=1.1"]


def _session(ctx, name, qemu_args):
    ctx.require_symbols("cz_usbh_submit", "cz_usbh_start", what="USB host stack")
    ctx.require_cmd("lsusb")
    if not ctx.czrun_has("--qemu-arg"):
        raise Skip("czrun has no --qemu-arg option")
    return shell_session(ctx, name, sd=ctx.sd_image(name), extra={"qemu_arg": list(qemu_args)})


def _wait_log(g, regex, timeout):
    try:
        g.wait(regex, timeout)
        return True
    except Fail:
        return False


@test("lan", "usbhost", slow=True)
def usbhost_lan(ctx):
    """Hub + CDC ECM adapter: enumerated (lsusb), eth0 gets a DHCP lease and is the default route,
    ping works; `usbhost stop` takes the link down and `usbhost start` brings it back."""
    g = _session(ctx, "usbhost-lan", _qemu_usb())
    try:
        check(_wait_log(g, r"eth0: ip " + IP_RX, 15), "eth0 got no DHCP lease (log: "
              + repr(g.log[-600:]) + ")")
        out = g.cmd("lsusb", timeout=5)
        check(re.search(r"0409:55aa .*Hub", out) and re.search(r"0525:a4a2 .*root|0525:a4a2 .*\d\.1", out),
              f"lsusb: {out.strip()[-300:]!r}")
        out = g.cmd("lsusb -v", timeout=5)
        check("-> hub" in out and "-> cdc-ecm" in out, f"drivers not bound: {out.strip()[-400:]!r}")
        out = g.cmd("ping -c 3 10.0.2.2", timeout=10, quiet_s=2.0)
        check(re.search(r"3 sent, [23] received", out), f"ping over eth0: {out.strip()[-300:]!r}")
        out = g.cmd("ifconfig", timeout=5)
        check(re.search(r"eth0 +UP,LINK,DEFAULT", out), f"ifconfig: {out.strip()[-300:]!r}")
        out = g.cmd("usbhost", timeout=5)
        check(re.search(r"host mode: on, root port connected", out) and "errors 0" in out,
              f"usbhost status: {out.strip()[-300:]!r}")

        m = g.mark()
        out = g.cmd("usbhost stop", timeout=8, expect=r"host mode off")
        check(re.search(r"eth0: link down", g.since(m)), "no link down after `usbhost stop`")
        out = g.cmd("lsusb", timeout=5)
        check("host mode is off" in out, f"lsusb after stop: {out.strip()!r}")

        m = g.mark()
        g.cmd("usbhost start", timeout=8, expect=r"host mode on")
        check(_wait_log(g, r"eth0: link up", 10), "eth0 did not come back after `usbhost start`")
        time.sleep(1.0)
        out = g.cmd("ping -c 2 10.0.2.2", timeout=10, quiet_s=2.0)
        check(re.search(r"2 sent, [12] received", out), f"ping after restart: {out.strip()[-300:]!r}")
        check(not g.faulted(), "kernel fault")
    finally:
        g.stop()
    return "hub + ECM, DHCP, ping, stop/start"


@test("idle", "usbhost", slow=True)
def usbhost_idle(ctx):
    """Without a USB device the controller is powered off again after the boot probe (no USB
    interrupts while idle), and lsusb says host mode is off."""
    g = _session(ctx, "usbhost-idle", [])
    try:
        out = g.cmd("usbhost", timeout=5)
        check("host mode: off" in out, f"host mode left on without a device: {out.strip()!r}")
        out = g.cmd("lsusb", timeout=5)
        check("host mode is off" in out, f"lsusb: {out.strip()!r}")
    finally:
        g.stop()
    return "controller off"
