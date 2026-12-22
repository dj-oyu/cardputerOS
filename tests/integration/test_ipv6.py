"""IPv6 in the emulator: libslirp as the router (SLAAC, RDNSS), names from CZEMU_DNS and dead
addresses from CZEMU_BLACKHOLE (emu/core/net_slirp.c), a host server on [::1]."""
import contextlib
import functools
import http.server
import os
import re
import shutil
import socket
import subprocess
import threading
import time

from czlib import test, check, Skip, Fail
from test_net import _net_session, _wait_ip, _port_open, _need_net

ULA = "fd43:5a::"                  # the emulator's own prefix
GLOBAL = "2001:db8:43:5a::"        # documentation prefix: global for the guest's address selection
MAC_IID = "43:5aff:fe00:1"         # net.ipv6_id=mac with the emulator's MAC 02:43:5a:00:00:01


@contextlib.contextmanager
def _env(**kw):
    """The helper (czhelper) reads these when it starts."""
    old = {k: os.environ.get(k) for k in kw}
    os.environ.update(kw)
    try:
        yield
    finally:
        for k, v in old.items():
            os.environ.pop(k, None) if v is None else os.environ.__setitem__(k, v)


class _Server6(http.server.ThreadingHTTPServer):
    address_family = socket.AF_INET6


def _server(cls, addr, root):
    class Quiet(http.server.SimpleHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def do_GET(self):
            self.server.hosts.append(self.headers.get("Host"))
            super().do_GET()
    os.makedirs(root, exist_ok=True)
    with open(os.path.join(root, "f.txt"), "w") as f:
        f.write("six\n" * 20000)
    try:
        srv = cls((addr, 0), functools.partial(Quiet, directory=root))
    except OSError as e:
        raise Skip(f"host cannot listen on {addr}: {e}")
    srv.hosts = []
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def _wait_ip6(g, prefix, timeout=20):
    p = re.escape(prefix.rstrip(":"))
    m = g.wait(rf"ipv6 ({p}:[0-9a-f:]+)", timeout=timeout)
    check(m, f"no address in {prefix}/64 (log: ipv6 ...)")
    return m.group(1)


@test("slaac", "ipv6", slow=True)
def ipv6_slaac(ctx):
    """An address from the router's prefix plus a link-local one, neither with the MAC inside and
    the same after a reboot; router and RDNSS server in ifconfig; ping -6 to the router, to a
    link-local address with a zone, to ::1 and to an address without a route."""
    ctx.require_cmd("ping")
    sd = ctx.sd_image("ipv6-slaac")
    with _env(CZEMU_NET6=ULA):
        g = _net_session(ctx, "ipv6-slaac", sd=sd)
        try:
            a = _wait_ip6(g, ULA)
            out = g.cmd("ifconfig")
            check(re.search(r"inet6 fe80::\S+/64 link", out), f"no link-local address: {out[-400:]}")
            check(a in out and "local" in out, f"ifconfig does not show {a}: {out[-400:]}")
            check("ff:fe" not in a and MAC_IID not in out, f"address made from the MAC: {a}")
            check(re.search(r"router6 fe80::2", out), "no router")
            for host in (ULA + "2", "fe80::2%pv0", "::1", "-6 localhost"):
                o = g.cmd(f"ping -c 2 {host}", timeout=8, expect=r"2 sent, \d received")
                check("2 received" in o, f"ping {host}: {o[-200:]!r}")
            o = g.cmd("ping -c 1 fe80::2%eth9", timeout=5)
            check("cannot resolve" in o, f"unknown zone: {o[-200:]!r}")
        finally:
            g.stop()
        g = _net_session(ctx, "ipv6-slaac2", sd=sd)
        try:
            b = _wait_ip6(g, ULA)
        finally:
            g.stop()
    check(a == b, f"the address changed over a reboot: {a} / {b}")
    return f"{a}, stable"


@test("dns-tcp", "ipv6", slow=True)
def ipv6_dns_tcp(ctx):
    """With a global prefix: nslookup shows A and AAAA; `http`, `wget` and `curl` reach a server on
    the host's [::1] by name (AAAA only), by [address]:port, and prefer IPv6 for a name with both;
    netstat shows the listener for both families."""
    ctx.require_cmd("http")
    host6 = GLOBAL + "2"
    root = ctx.artifact("ipv6-www")
    s6, s4 = _server(_Server6, "::1", root), _server(http.server.ThreadingHTTPServer, "127.0.0.1", root)
    dns = f"six.test={host6},both.test={host6},both.test=10.0.2.2,four.test=10.0.2.2,none.test"
    try:
        with _env(CZEMU_NET6=GLOBAL, CZEMU_DNS=dns):
            g = _net_session(ctx, "ipv6-tcp")
        try:
            check(_wait_ip(ctx, g), "no DHCP lease")
            _wait_ip6(g, GLOBAL)
            o = g.cmd("nslookup both.test")
            check("-> 10.0.2.2" in o and f"-> {host6}" in o, f"nslookup both.test: {o!r}")
            check("not found" in g.cmd("nslookup none.test"), "none.test must not be found")
            p6, p4 = s6.server_address[1], s4.server_address[1]
            for url in (f"six.test:{p6}", f"[{host6}]:{p6}", f"both.test:{p6}"):
                o = g.cmd(f"http http://{url}/f.txt", timeout=15, expect=r"status \d+|failed")
                check("status 200, body 80000" in o, f"http {url}: {o!r}")
            check(s6.hosts[1] == f"[{host6}]:{p6}" or s6.hosts[1] == f"[{host6}]", f"Host header {s6.hosts[1]!r}")
            o = g.cmd(f"http http://four.test:{p4}/f.txt", timeout=15, expect=r"status \d+|failed")
            check("status 200" in o, f"http four.test: {o!r}")
            if ctx.info.has_cmd("wget"):
                g.cmd(f"wget -O /tmp/w.txt http://six.test:{p6}/f.txt", timeout=15, quiet_s=2)
                o = g.cmd("wc /tmp/w.txt")
                check("80000" in o, f"wget over IPv6: {o!r}")
            o = g.cmd("netstat")
        finally:
            g.stop()
        check(re.search(r"\*:22\s+\*:\*\s+LISTEN", o), f"sshd does not listen on both families: {o[-400:]!r}")
        return f"{len(s6.hosts)} requests over IPv6, {len(s4.hosts)} over IPv4"
    finally:
        s6.shutdown()
        s4.shutdown()


@test("fallback", "ipv6", slow=True)
def ipv6_fallback(ctx):
    """A name whose IPv6 address does not answer: IPv4 after 250 ms, and after two such
    connections IPv4 comes first (no delay any more).  Without IPv6 in the network, a name with
    both addresses connects at once."""
    ctx.require_cmd("http")
    dead = GLOBAL + "dead"
    srv = _server(http.server.ThreadingHTTPServer, "127.0.0.1", ctx.artifact("ipv6-www"))
    dns = f"broken.test={dead},broken.test=10.0.2.2"

    def fetch(g):
        o = g.cmd(f"http http://broken.test:{srv.server_address[1]}/f.txt", timeout=15, expect=r"status \d+|failed")
        m = re.search(r"status 200, body 80000 bytes, (\d+) ms", o)
        check(m, f"http broken.test: {o!r}")
        return int(m.group(1))
    try:
        with _env(CZEMU_NET6=GLOBAL, CZEMU_DNS=dns, CZEMU_BLACKHOLE=dead):
            g = _net_session(ctx, "ipv6-fallback")
        try:
            check(_wait_ip(ctx, g), "no DHCP lease")
            _wait_ip6(g, GLOBAL)
            times = [fetch(g) for _ in range(4)]
            o = g.cmd(f"http http://[{dead}]:80/", timeout=15, expect=r"status \d+|failed")
            check("failed" in o, f"dead address: {o!r}")
        finally:
            g.stop()
        check(240 <= times[0] < 1200, f"first connection took {times[0]} ms")
        check(max(times[2:]) < 200, f"IPv6 still tried first: {times} ms")
        with _env(CZEMU_NET6="off", CZEMU_DNS=dns):
            g = _net_session(ctx, "ipv6-none")
        try:
            check(_wait_ip(ctx, g), "no DHCP lease")
            time.sleep(3)
            plain = [fetch(g) for _ in range(2)]
        finally:
            g.stop()
        check(max(plain) < 200, f"no IPv6 network: {plain} ms")
        return f"dead IPv6: {times} ms, no IPv6: {plain} ms"
    finally:
        srv.shutdown()


@test("ssh", "ipv6", slow=True)
def ipv6_ssh(ctx):
    """The host's OpenSSH logs in over IPv6 (net.ipv6_id=mac gives a known address to forward
    [::1] to); the log names the peer as [address]:port; the device's ssh client connects to its
    own sshd at [::1]:22."""
    _need_net(ctx)
    if not shutil.which("ssh") or not shutil.which("ssh-keygen"):
        raise Skip("host has no OpenSSH client")
    kdir = ctx.artifact("ipv6-ssh")
    os.makedirs(kdir, exist_ok=True)
    key = os.path.join(kdir, "id_ed25519")
    if not os.path.exists(key):
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "cz-itest", "-f", key], check=True)
    sd = ctx.sd_image("ipv6-ssh", authorized_keys=key + ".pub", settings=["net.ipv6_id=mac"])
    with socket.socket(socket.AF_INET6) as s:
        try:
            s.bind(("::1", 0))
        except OSError:
            raise Skip("host has no IPv6 loopback")
        port = s.getsockname()[1]
    guest = ULA + MAC_IID
    from test_shell import shell_session
    with _env(CZEMU_NET6=ULA):
        g = shell_session(ctx, "ipv6-ssh", sd=sd, net=True, extra={
            "net_link_up": True, "ssh_port": 0, "hostfwd": [f"tcp:{port}-[{guest}]:22"]})
    try:
        a = _wait_ip6(g, ULA)
        check(a.endswith(MAC_IID), f"net.ipv6_id=mac gave {a}")
        r = subprocess.run(["ssh", "-p", str(port), "-i", key, "-o", "StrictHostKeyChecking=no",
                            "-o", "UserKnownHostsFile=/dev/null", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10",
                            "-o", "LogLevel=ERROR", "cardputer@::1", "echo over six"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=40)
        check(r.returncode == 0 and "over six" in r.stdout, f"ssh: rc={r.returncode} {r.stdout[-300:]!r}")
        check(g.wait(r"sshd?: \[fd43:5a::2\]:\d+: accepted publickey", timeout=5), "peer address not in the log")
        g.serial("ssh -l cardputer [::1]:22 echo loop six\n")
        if g.wait(r"yes/no|\(y/n\)|assword", timeout=10):
            g.serial("yes\n")
        check(g.wait(r"assword", timeout=10), "device ssh client: no password prompt")
        g.serial("cardputer\n")
        check(g.wait(r"(?m)^loop six", timeout=10), "device ssh client: command did not run")
    finally:
        g.stop()
    return f"[::1]:{port} -> {a}"


@test("only", "ipv6", slow=True)
def ipv6_only(ctx):
    """A network without IPv4: sshd listens, the router's DNS server is used, `http` by name
    works, and the device settles down (no retry storm: net thread wakeups over 10 s)."""
    ctx.require_cmd("http")
    srv = _server(_Server6, "::1", ctx.artifact("ipv6-www"))
    try:
        with _env(CZEMU_NET4="off", CZEMU_NET6=GLOBAL, CZEMU_DNS=f"six.test={GLOBAL}2"):
            g = _net_session(ctx, "ipv6-only")
        try:
            a = _wait_ip6(g, GLOBAL)
            check(g.wait(r"sshd: listening on \[2001:db8:", timeout=5), "sshd does not listen")
            check(g.wait(r"mdns: \S+\.local on", timeout=10), "mDNS did not start")
            if "dns6" not in g.cmd("ifconfig"):
                raise Skip("libslirp announces no DNS server (host without one for IPv6)")
            o = g.cmd(f"http http://six.test:{srv.server_address[1]}/f.txt", timeout=15, expect=r"status \d+|failed")
            check("status 200" in o, f"http six.test: {o!r}")
            time.sleep(8)
            w = []
            for _ in range(2):
                w.append(int(re.search(r"thread wakeups (\d+)", g.cmd("netstat")).group(1)))
                time.sleep(10)
        finally:
            g.stop()
    finally:
        srv.shutdown()
    check(w[1] - w[0] < 60, f"{w[1] - w[0]} wakeups of the net thread in 10 s")
    return f"{a}, {w[1] - w[0]} net wakeups in 10 s"


@test("off", "ipv6", slow=True)
def ipv6_off(ctx):
    """net.ipv6=0: no address, not a single IPv6 frame, IPv4 and mDNS as usual."""
    with _env(CZEMU_NET6=ULA):
        g = _net_session(ctx, "ipv6-off", sd=ctx.sd_image("ipv6-off", settings=["net.ipv6=0"]))
    try:
        check(_wait_ip(ctx, g), "no DHCP lease")
        check(g.wait(r"mdns: \S+\.local on", timeout=10), "mDNS did not start")
        out = g.cmd("ifconfig")
        check("inet6 f" not in out, f"has an address: {out[-300:]!r}")
        st = g.cmd("netstat -s")
        m = re.search(r"nd6\s+xmit (\d+)", st)
        check(m and m.group(1) == "0", "neighbour discovery ran")
        o = g.cmd(f"ping -c 1 {ULA}2", timeout=6, expect="received")
        check("0 received" in o, f"ping over IPv6 worked: {o!r}")
    finally:
        g.stop()
    return "IPv4 only"
