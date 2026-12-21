"""Networking in the emulator (czrun --net: PV netdev + libslirp NAT), SSH, WiFi/BT simulators."""
import os
import re
import shutil
import socket
import subprocess
import time

from czlib import test, check, Skip, Fail
from test_shell import shell_session

IP_RX = r"\b10\.0\.2\.(1[5-9]|[2-9]\d)\b"     # slirp DHCP range 10.0.2.15+


def _need_net(ctx):
    if not ctx.czrun_has("--net"):
        raise Skip("czrun has no --net option yet (emu agent)")
    ctx.require_symbols("cz_netdev_register", "cz_net_info", what="network stack")


def _free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def _net_session(ctx, name, sd=None, link_up=True, **kw):
    """Boot with the czhelper NAT. link_up=True: Ethernet-like link from boot (no WiFi association)."""
    _need_net(ctx)
    extra = {"net_link_up": True} if link_up else {}
    extra["ssh_port"] = _free_port()     # 2222 may be taken by other emulator instances
    g = shell_session(ctx, name, sd=sd or ctx.sd_image(name), net=True, extra=extra, **kw)
    return g


def _wait_ip(ctx, g, timeout=20):
    """Wait for a DHCP lease; uses the log and (if present) ifconfig/ip/net."""
    t0 = time.time()
    cmd = ctx.info.first_cmd("ifconfig", "ip", "net", "netstat")
    while time.time() - t0 < timeout:
        m = re.search(IP_RX, g.log)
        if m:
            return m.group(0)
        if cmd:
            out = g.cmd(cmd, timeout=5)
            m = re.search(IP_RX, out)
            if m:
                return m.group(0)
        time.sleep(1.0)
    return None


@test("dhcp", "net", slow=True)
def net_dhcp(ctx):
    """Guest gets an address from the slirp DHCP server (10.0.2.15)."""
    g = _net_session(ctx, "net-dhcp")
    try:
        ip = _wait_ip(ctx, g)
    finally:
        g.stop()
    check(ip, "no DHCP lease (no 10.0.2.x address in the log / ifconfig)")
    return f"lease {ip}"


@test("ping", "net", slow=True)
def net_ping(ctx):
    """`ping 10.0.2.2` (slirp gateway) gets replies."""
    ping = ctx.require_cmd("ping")
    g = _net_session(ctx, "net-ping")
    try:
        check(_wait_ip(ctx, g), "no DHCP lease")
        out = g.cmd(f"{ping} 10.0.2.2", timeout=12, quiet_s=2.5)
    finally:
        g.stop()
    check(re.search(r"bytes from|reply|time[=<]|alive|seq=", out, re.I) and
          not re.search(r"100% (packet )?loss|timeout|unreachable", out, re.I),
          f"no ping reply: {out.strip()[-300:]!r}")
    summary = [ln for ln in out.splitlines() if re.search(r"packets|loss|rtt|min/avg", ln)]
    replies = [ln for ln in out.splitlines() if re.search(r"bytes from|time[=<]", ln)]
    return (summary or replies or ["ok"])[-1].strip()[:100]


def _ssh_port(ctx, g):
    p = getattr(g.emu, "ssh_port", 0)
    if p:
        return p
    m = re.search(r"(\d{4,5})\s*(?:->|→)\s*(?:guest\s*)?(?:port\s*)?:?22\b", ctx.czrun_help)
    return int(m.group(1)) if m else 2222


def _port_open(port, timeout=1.0):
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=timeout):
            return True
    except OSError:
        return False


@test("login", "ssh", slow=True)
def ssh_login(ctx):
    """Host OpenSSH client logs into the guest sshd with an ed25519 key and runs a command;
    password login (ssh.password) is tried via SSH_ASKPASS."""
    _need_net(ctx)
    ctx.require_symbols("cz_sshd_start", what="sshd")
    if not shutil.which("ssh") or not shutil.which("ssh-keygen"):
        raise Skip("host has no OpenSSH client")
    kdir = ctx.artifact("ssh")
    os.makedirs(kdir, exist_ok=True)
    key = os.path.join(kdir, "id_ed25519")
    if not os.path.exists(key):
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "cz-itest", "-f", key], check=True)
    sd = ctx.sd_image("ssh", authorized_keys=key + ".pub", settings=["ssh.enabled=1", "ssh.password=cardputer"])
    g = _net_session(ctx, "ssh-login", sd=sd)
    port = _ssh_port(ctx, g)
    results = {}
    try:
        check(_wait_ip(ctx, g), "no DHCP lease")
        t0 = time.time()
        while time.time() - t0 < 10 and not _port_open(port):
            time.sleep(0.5)
        check(_port_open(port), f"nothing listens on host port {port} (forward to guest :22)")
        base = ["ssh", "-p", str(port), "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
                "-o", "ConnectTimeout=10", "-o", "LogLevel=ERROR"]
        user = "cardputer@127.0.0.1"
        cmd = "version" if ctx.info.has_cmd("version") else "help"
        r = subprocess.run(base + ["-i", key, "-o", "BatchMode=yes", "-o", "PasswordAuthentication=no", user, cmd],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=40)
        results["key"] = (r.returncode, r.stdout.strip()[-200:])
        # password via SSH_ASKPASS
        askpass = os.path.join(kdir, "askpass.sh")
        with open(askpass, "w") as f:
            f.write("#!/bin/sh\necho cardputer\n")
        os.chmod(askpass, 0o755)
        env = dict(os.environ, SSH_ASKPASS=askpass, SSH_ASKPASS_REQUIRE="force", DISPLAY=":0")
        r = subprocess.run(base + ["-o", "PubkeyAuthentication=no", "-o", "PreferredAuthentications=password,keyboard-interactive",
                                   "-o", "NumberOfPasswordPrompts=1", user, cmd],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=40, env=env,
                           stdin=subprocess.DEVNULL)
        results["password"] = (r.returncode, r.stdout.strip()[-200:])
    finally:
        g.stop()
    ok = {k: v[0] == 0 and v[1] != "" for k, v in results.items()}
    with open(os.path.join(kdir, "results.txt"), "w") as f:
        f.write(repr(results))
    if not any(ok.values()):
        raise Fail("ssh login failed: " + "; ".join(f"{k}: rc={v[0]} {v[1]!r}" for k, v in results.items()))
    return ", ".join(f"{k} auth {'OK' if ok[k] else 'FAILED (rc=%d %r)' % (results[k][0], results[k][1][:80])}"
                     for k in results)


@test("scan", "wifi", slow=True)
def wifi_scan(ctx):
    """`wifi scan` lists the access points simulated by the emulator (CardputerNet, CafeFree, ...)."""
    _need_net(ctx)
    ctx.require_symbols("cz_wifi_scan", what="WiFi manager")
    wifi = ctx.require_cmd("wifi")
    g = _net_session(ctx, "wifi-scan", link_up=False)
    try:
        g.cmd(f"{wifi} on", timeout=8)
        out = g.cmd(f"{wifi} scan", timeout=15, quiet_s=2.0)
    finally:
        g.stop()
    check("CardputerNet" in out, f"simulated AP CardputerNet not listed: {out.strip()[-300:]!r}")
    lines = [ln for ln in out.splitlines() if re.search(r"CardputerNet|CafeFree|Neighbor", ln)]
    return f"{len(lines)} APs: " + " | ".join(re.sub(r"\s+", " ", ln.strip())[:40] for ln in lines[:3])


@test("connect", "wifi", slow=True)
def wifi_connect(ctx):
    """`wifi connect CardputerNet cardputer` associates (WPA2, simulated) and DHCP gives an address."""
    _need_net(ctx)
    ctx.require_symbols("cz_wifi_connect", what="WiFi manager")
    wifi = ctx.require_cmd("wifi")
    g = _net_session(ctx, "wifi-connect", link_up=False)
    try:
        g.cmd(f"{wifi} on", timeout=8)
        out = g.cmd(f"{wifi} connect CardputerNet cardputer", timeout=20, quiet_s=2.0)
        ip = _wait_ip(ctx, g, 20)
        st = g.cmd(f"{wifi} status", timeout=8) if ip else ""
    finally:
        g.stop()
    check(ip, f"no IP address after connecting: {out.strip()[-300:]!r}")
    st = re.sub(r"\s+", " ", st.strip())[-80:]
    return f"associated, lease {ip}" + (f"; status: {st}" if st else "")


@test("restart", "wifi", slow=True)
def wifi_restart(ctx):
    """`wifi restart` powers the radio off and on and rejoins the network (the same path the driver's
    stall recovery takes), then the network works again."""
    _need_net(ctx)
    ctx.require_symbols("cz_wifi_restart", what="WiFi radio restart")
    wifi = ctx.require_cmd("wifi")
    g = _net_session(ctx, "wifi-restart", link_up=False)
    try:
        g.cmd(f"{wifi} on", timeout=8)
        g.cmd(f"{wifi} connect CardputerNet cardputer", timeout=20, quiet_s=2.0)
        check(_wait_ip(ctx, g, 20), "no IP address after the first connect")
        mark = len(g.log)
        out = g.cmd(f"{wifi} restart", timeout=40, expect=r"restarted, (connected to \S+|not connected)")
        st = g.cmd(f"{wifi} status", timeout=8)
        ping = g.cmd("ping -c 2 10.0.2.2", timeout=15, expect=r"\d+ sent, \d+ received")
        log = g.log[mark:]
    finally:
        g.stop()
    check("restarted, connected to CardputerNet" in out, f"not rejoined: {out.strip()[-300:]!r}")
    check(re.search(r"radio off", log) and re.search(r"radio on", log), f"radio not power-cycled: {log[-500:]!r}")
    check("CardputerNet" in st and "connected" in st, f"status after restart: {st.strip()[-200:]!r}")
    check(re.search(r"sent, [12] received", ping), f"no ping after the restart: {ping.strip()[-200:]!r}")
    return "radio off/on, rejoined CardputerNet, ping answered"


@test("scan", "bt", slow=True)
def bt_scan(ctx):
    """`bt scan` finds devices of the emulator's Bluetooth controller simulator."""
    ctx.require_symbols("cz_bt_scan", what="Bluetooth")
    bt = ctx.require_cmd("bt")
    _need_net(ctx)          # the BT controller simulator lives in czhelper (--net)
    g = _net_session(ctx, "bt-scan", link_up=False)
    try:
        g.cmd(f"{bt} on", timeout=8)
        out = g.cmd(f"{bt} scan 4", timeout=25, expect=r"found \d+ device|no devices|failed|is off")
    finally:
        g.stop()
    devs = re.findall(r"(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}", out)
    check(devs, f"no devices found: {out.strip()[-300:]!r}")
    return f"{len(set(devs))} devices"


@test("dns", "net", slow=True)
def net_dns(ctx):
    """`nslookup example.com` resolves through the slirp DNS proxy (needs internet on the host)."""
    ns = ctx.require_cmd("nslookup")
    try:
        socket.getaddrinfo("example.com", 80)
    except OSError:
        raise Skip("host has no DNS/internet")
    g = _net_session(ctx, "net-dns")
    try:
        check(_wait_ip(ctx, g), "no DHCP lease")
        out = g.cmd(f"{ns} example.com", timeout=12, quiet_s=1.5)
    finally:
        g.stop()
    m = re.search(r"\b(\d{1,3}(?:\.\d{1,3}){3})\b", out[len(ns) + 12:])
    check(m, f"no address in nslookup output: {out.strip()[-200:]!r}")
    return f"example.com -> {m.group(1)}"


@test("client", "ssh", slow=True)
def ssh_client(ctx):
    """The guest's own SSH client logs into the guest sshd over loopback (password auth) and runs a command."""
    ctx.require_symbols("cz_ssh_connect", "cz_sshd_start", what="ssh client/server")
    ssh = ctx.require_cmd("ssh")
    g = _net_session(ctx, "ssh-client", sd=ctx.sd_image("ssh-client", settings=["ssh.enabled=1",
                                                                              "ssh.password=cardputer"]))
    try:
        time.sleep(1.0)
        m0 = g.mark()
        g.serial(f"{ssh} tester@127.0.0.1 version\n")
        steps = []
        for _ in range(4):
            m = g.wait(r"\(yes/no[^)]*\)\??|[Pp]assword:|CardputerOS \d|refused|failed|error", 20, start=m0)
            if not m:
                break
            tok = m.group(0)
            steps.append(tok)
            m0 = m.end()
            if tok.startswith("(yes"):
                g.serial("yes\n")
            elif "assword" in tok:
                g.serial("cardputer\n")
            else:
                break
        g.wait_quiet(1.0, 8)
        out = g.log
    finally:
        g.stop()
    check(steps and steps[-1].startswith("CardputerOS"),
          f"ssh client did not get the remote command output (steps {steps}): {out[-400:]!r}")
    return "loopback login + remote `version`: " + " -> ".join(s.split(':')[0] for s in steps)
