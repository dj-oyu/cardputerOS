"""Networking in the emulator (czrun --net: PV netdev + libslirp NAT), SSH, WiFi/BT simulators."""
import os
import re
import shutil
import socket
import subprocess
import time

from czlib import test, check, Skip, Fail
from test_shell import shell_session

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))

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
    extra = {**(kw.pop("extra", None) or {}), **({"net_link_up": True} if link_up else {})}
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


@test("hid", "bt", slow=True)
def bt_keyboard(ctx):
    """A Bluetooth keyboard and an LE keyboard: scan, pair, type a command into the Terminal app; both connect
    again by themselves after a lost link and after Bluetooth was off."""
    ctx.require_symbols("cz_bt_is_input_active", what="Bluetooth keyboards")
    _need_net(ctx)
    g = _net_session(ctx, "bt-keyboard", link_up=False)

    def dev(cmd):
        check(g.emu.helper_control(f"btdev {cmd}"), f"simulator: {cmd}")

    def type_(name, text):
        for c in text:
            usage = {" ": 0x2C, "\n": 0x28, "/": 0x38}.get(c) or 4 + ord(c) - ord("a")
            dev(f"report {name} 010000{usage:02x}0000000000")
            dev(f"report {name} 010000000000000000")
    try:
        g.cmd("bt on", timeout=8)
        g.cmd("bt scan 4", timeout=25, expect=r"found \d+ device")
        for name, short in (("BT Keyboard", "BT"), ("LE Keyboard", "LE")):
            m = g.mark()
            g.cmd(f"bt pair {name}", timeout=20, expect=r"bt pair: \w+")
            check(g.wait(r"keyboard \+ mouse connected", 5, start=m), f"{name}: not usable: {g.since(m)[-500:]!r}")
            g.serial("app terminal\n")
            time.sleep(1.0)
            f = short.lower()
            type_(short, f"touch /tmp/{f}a\n")
            time.sleep(0.5)
            check(f"{f}a" in g.cmd("ls /tmp"), f"{name}: typing does not arrive")
            m = g.mark()
            dev(f"drop {short}")
            check(g.wait(r"keyboard gone", 3, start=m), f"{name}: still there after the link was lost")
            time.sleep(0.5)
            dev(f"connect {short}")
            check(g.wait(r"keyboard \+ mouse connected", 6, start=m), f"{name}: no reconnect: {g.since(m)[-500:]!r}")
            type_(short, f"touch /tmp/{f}b\n")
            time.sleep(0.5)
            check(f"{f}b" in g.cmd("ls /tmp"), f"{name}: typing does not arrive after a reconnect")
        g.shot(ctx.artifact("bt-keyboard.png"))
        g.cmd("bt off", timeout=8)
        g.cmd("bt on", timeout=8)
        time.sleep(1.0)
        for short in ("BT", "LE"):
            m = g.mark()
            dev(f"connect {short}")
            check(g.wait(r"keyboard \+ mouse connected", 6, start=m), f"{short}: no reconnect after off/on")
        g.serial("app settings\n")
        time.sleep(0.8)
        for k in ("DOWN", "DOWN", "ENTER", "DOWN", "DOWN", "DOWN", "ENTER", "i"):
            g.key(k)
            time.sleep(0.5)
        g.shot(ctx.artifact("bt-keyboard-info.png"))
        g.key("ESC")
        g.key("ESC")
        time.sleep(0.4)
        for k in ("DOWN", "DOWN"):              # reconnect, AAC
            g.key(k)
            time.sleep(0.3)
        g.shot(ctx.artifact("bt-settings.png"))
        check(g.cmd("bt devices").count("[input]") == 2, "bt devices does not show two input devices")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return "BR/EDR and LE: pair, type, reconnect"


@test("microphone", "bt", slow=True)
def bt_microphone(ctx):
    """The microphone of Bluetooth headphones (hands-free profile): chosen by itself, hears the simulator's 600 Hz
    twice in a row."""
    ctx.require_symbols("bt_hfp_init", what="Bluetooth microphones")
    _need_net(ctx)
    g = _net_session(ctx, "bt-mic", link_up=False)
    try:
        g.cmd("bt on", timeout=8)
        g.cmd("bt scan 4", timeout=25, expect=r"found \d+ device")
        check(not re.search(r"bluetooth\s+available", g.cmd("mic status")), "a microphone without headphones")
        m = g.mark()
        g.serial("bt audio CZ Headphones\n")
        check(g.wait(r"audio output -> bluetooth", 15, start=m), f"not connected: {g.since(m)[-400:]!r}")
        time.sleep(0.5)
        check(re.search(r"bluetooth\s+available", g.cmd("mic status")), "mic status does not list the headphones")
        for source in ("bluetooth", ""):
            out = g.cmd(f"mic level 2 {source}", timeout=12, expect=r"(?s)Hz.*microphone off", quiet_s=1.5)
            hz = [int(x) for x in re.findall(r"~(\d+) Hz", out)]
            check("bluetooth" in out and hz and abs(hz[-1] - 600) < 15, f"mic level: {out!r}")
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return "600 Hz twice"


@test("music_codecs", "bt", slow=True)
def bt_music_codecs(ctx):
    """Music to Bluetooth headphones as AAC and, with bt.codec=sbc, as SBC: the simulated headphones decode every
    packet, no underruns."""
    ctx.require_symbols("cz_aac_enc_frame", what="the AAC encoder")
    _need_net(ctx)
    g = _net_session(ctx, "bt-codecs", link_up=False)
    try:
        g.cmd("bt on", timeout=8)
        g.cmd("bt scan 4", timeout=25, expect=r"found \d+ device")
        for codec, name in (("auto", "AAC"), ("sbc", "SBC")):
            g.cmd(f"cfg set bt.codec {codec}")
            m = g.mark()
            g.serial("bt audio CZ Headphones\n")
            check(g.wait(rf"audio output -> bluetooth \({name}", 15, start=m), f"not {name}: {g.since(m)[-400:]!r}")
            g.cmd("beep 440 3000", timeout=8, quiet_s=3.5)
            check("bad" not in g.since(m), f"{name}: bad packets: {g.since(m)[-400:]!r}")
            check(f"{name}" in g.cmd("bt status"), f"bt status does not say {name}")
            g.cmd("bt audio off", timeout=8)
        check(not g.faulted(), f"fault: {g.faulted()}")
    finally:
        g.stop()
    return "AAC, SBC"


@test("audio_output", "bt", slow=True)
def bt_audio_output(ctx):
    """Settings > Sound > Output finds, pairs and connects Bluetooth headphones from Bluetooth off, lists them
    afterwards, and switches back to the speaker."""
    ctx.require_symbols("cz_bt_audio_connect", what="Bluetooth audio")
    _need_net(ctx)
    g = _net_session(ctx, "bt-audio-output", link_up=False)

    def keys(*names):
        for k in names:
            g.key(k)
            time.sleep(0.4)
    try:
        g.cmd("bt off", timeout=8)
        m = g.mark()
        g.cmd("app settings")
        check(g.wait(r"ui: app settings started", 4, start=m), "settings did not start")
        time.sleep(0.8)
        keys("DOWN", "DOWN", "DOWN", "ENTER", "DOWN", "DOWN", "ENTER")
        g.shot(ctx.artifact("bt-output-menu.png"))
        keys("DOWN", "ENTER")                       # Find Bluetooth audio...
        time.sleep(12)
        g.shot(ctx.artifact("bt-output-found.png"))
        keys("i")
        g.shot(ctx.artifact("bt-info-found.png"))
        keys("ESC")
        keys("ENTER")
        g.shot(ctx.artifact("bt-output-device.png"))
        m = g.mark()
        keys("ENTER")                               # Use as audio output
        check(g.wait(r"audio output -> bluetooth \(AAC", 12, start=m), f"not connected: {g.log[m:][-400:]!r}")
        time.sleep(3)
        g.shot(ctx.artifact("bt-output-connected.png"))
        keys("ENTER")
        g.shot(ctx.artifact("bt-output-menu2.png"))
        m = g.mark()
        keys("UP", "ENTER")                         # Speaker
        check(g.wait(r"audio output -> local", 6, start=m), "not back on the speaker")
        time.sleep(0.5)
        keys("ENTER", "DOWN")                       # the paired headphones, without a scan
        m = g.mark()
        keys("ENTER")
        check(g.wait(r"audio output -> bluetooth", 10, start=m), "paired headphones did not reconnect")
        time.sleep(2.5)
        # off and on: the headphones come back by themselves, volume linked
        m = g.mark()
        g.cmd("bt off", timeout=8)
        g.cmd("bt on", timeout=8)
        check(g.wait(r"audio output -> bluetooth", 12, start=m), "no reconnect after power on")
        check(g.wait(r"volume linked", 5, start=m), "no absolute volume")
        time.sleep(1)
        # Bluetooth > Paired devices > I
        keys("ESC", "UP", "ENTER", "DOWN", "DOWN", "DOWN", "ENTER", "i")
        time.sleep(0.5)
        g.shot(ctx.artifact("bt-info-connected.png"))
    finally:
        g.stop()
    return "off -> scan -> pair -> headphones -> speaker -> headphones"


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


def _http_server(root):
    """A threaded HTTP server for ROOT on 127.0.0.1 (the guest reaches it as 10.0.2.2)."""
    import functools
    import http.server
    import threading

    class Quiet(http.server.SimpleHTTPRequestHandler):
        def log_message(self, *a):
            pass

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=root))
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def _openssl(*args, cwd=None):
    r = subprocess.run(["openssl"] + list(args), cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode != 0:
        raise Fail("openssl " + " ".join(args[:2]) + ": " + r.stdout[-300:])


def _test_pki(d):
    """A test CA and three server certificates signed by it: "ip" for the address 10.0.2.2 (the
    host as the guest sees it; subjectAltName IP), "dns" naming it as a DNS name only (not valid
    for an IP address) and "wrong" for wrong.example.  ECDSA P-256 keys, valid for 2 days."""
    os.makedirs(d, exist_ok=True)
    _openssl("req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes",
             "-keyout", "ca.key", "-out", "ca.pem", "-days", "2", "-subj", "/CN=CardputerOS test CA",
             "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign", cwd=d)
    for name, cn, san in (("ip", "10.0.2.2", "IP:10.0.2.2"), ("dns", "10.0.2.2", "DNS:10.0.2.2"),
                          ("wrong", "wrong.example", "DNS:wrong.example")):
        _openssl("req", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes",
                 "-keyout", f"{name}.key", "-out", f"{name}.csr", "-subj", f"/CN={cn}", cwd=d)
        with open(os.path.join(d, f"{name}.ext"), "w") as f:
            f.write(f"subjectAltName={san}\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\n")
        _openssl("x509", "-req", "-in", f"{name}.csr", "-CA", "ca.pem", "-CAkey", "ca.key", "-CAcreateserial",
                 "-out", f"{name}.pem", "-days", "2", "-extfile", f"{name}.ext", cwd=d)


def _https_server(root, cert, key):
    import ssl
    srv = _http_server(root)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(cert, key)
    srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
    return srv


@test("tls", "net", slow=True)
def net_tls(ctx):
    """HTTPS against a host server with a test CA on the card (/sd/system/certs/test-ca.pem): `tls`
    shows a verified ECDHE handshake, `wget` downloads a 1.3 MB text file intact (line count and
    last line), `curl -I` prints the headers; a certificate for another name is refused (`wget`
    fails, `wget -k` works), so is one that names the address only as a DNS name, and with the CA
    file gone (`tls ca reload`) the good server is refused too."""
    ctx.require_symbols("cz_tls_connect", "cz_http_get", what="TLS client")
    if not shutil.which("openssl"):
        raise Skip("host has no openssl")
    pki = ctx.artifact("tls-pki")
    shutil.rmtree(pki, ignore_errors=True)
    _test_pki(pki)
    root = ctx.artifact("tls-www")
    shutil.rmtree(root, ignore_errors=True)
    os.makedirs(root)
    nlines = 60000
    with open(os.path.join(root, "big.txt"), "w") as f:
        for i in range(nlines):
            f.write(f"line {i:06d} of the CardputerOS TLS test\n")
    good, bad, dns = (_https_server(root, os.path.join(pki, f"{n}.pem"), os.path.join(pki, f"{n}.key"))
                      for n in ("ip", "wrong", "dns"))
    gp, bp, dp = good.server_address[1], bad.server_address[1], dns.server_address[1]
    sd = ctx.sd_image("tls", extra=[(os.path.join(pki, "ca.pem"), "system/certs/test-ca.pem")])
    g = _net_session(ctx, "tls", sd=sd)
    try:
        check(_wait_ip(ctx, g), "no DHCP lease")
        out = g.cmd(f"tls 10.0.2.2:{gp}", timeout=30, expect=r"verified.*\n|tls: .*\n")
        check("(certificate chain verified)" in out and "ECDHE" in out,
              f"tls handshake: {out!r}")
        out = g.cmd(f"wget -O /sd/big.txt https://10.0.2.2:{gp}/big.txt", timeout=90,
                    expect=r"bytes in .*\n|wget: .*\n")
        check(re.search(r"/sd/big\.txt: \d+ bytes", out), f"wget: {out!r}")
        out = g.cmd("wc -l /sd/big.txt", timeout=20, expect=r"\d+ .*big")
        check(f"{nlines}" in out, f"line count: {out!r}")
        out = g.cmd("tail -n 1 /sd/big.txt", timeout=20, expect=r"line \d+")
        check(f"line {nlines - 1:06d} of the CardputerOS TLS test" in out, f"last line: {out!r}")
        out = g.cmd(f"curl -I https://10.0.2.2:{gp}/big.txt", timeout=30, expect=r"(?i)content-length.*\n|curl: .*\n")
        check(re.search(r"HTTP 200", out) and re.search(r"(?i)content-length: 2400000", out), f"curl -I: {out!r}")
        out = g.cmd(f"wget -O /sd/bad.txt https://10.0.2.2:{bp}/big.txt", timeout=30, expect=r"wget: .*\n|bytes in")
        check("wget:" in out and "bytes in" not in out, f"wrong name accepted: {out!r}")
        check(re.search(r"name|mismatch", out, re.I), f"no name error: {out!r}")
        out = g.cmd(f"wget -k -O /sd/bad.txt https://10.0.2.2:{bp}/big.txt", timeout=60, expect=r"bytes in .*\n|wget: .*\n")
        check(re.search(r"/sd/bad\.txt: \d+ bytes", out), f"wget -k: {out!r}")
        out = g.cmd(f"wget -O /sd/dns.txt https://10.0.2.2:{dp}/big.txt", timeout=30, expect=r"wget: .*\n|bytes in")
        check("wget:" in out and "bytes in" not in out and re.search(r"another server name", out),
              f"an IP in a DNS name accepted: {out!r}")
        g.cmd("rm /sd/system/certs/test-ca.pem")
        g.cmd("tls ca reload", timeout=15, expect=r"trust anchors")
        out = g.cmd(f"wget -O /sd/big2.txt https://10.0.2.2:{gp}/big.txt", timeout=30, expect=r"wget: .*\n|bytes in")
        check("wget:" in out and "bytes in" not in out, f"accepted without its CA: {out!r}")
    finally:
        g.stop()
        for s in (good, bad, dns):
            s.shutdown()
            s.server_close()
    return f"verified handshake, {nlines} lines intact, curl -I, wrong name / DNS-for-IP refused, -k, no CA refused"


@test("ota", "net", slow=True)
def net_ota(ctx):
    """Online updates from a release index served over the NAT (update.url = http://10.0.2.2:PORT/...):
    `update online` lists the OS package and the apps, `update fetch` downloads the .czu and checks
    it (size and SHA-256 from the index, then the package's own checks), `pkg install` brings back
    /sd/apps/hello.elf and the launcher registers it, `pkg remove` deletes it; a file that does
    not match its SHA-256 is refused and leaves nothing behind."""
    ctx.require_symbols("cz_ota_check", "cz_http_get", what="online updates")
    hello = os.path.join(ctx.build_dir, "elfapps", "hello.elf")
    if not os.path.exists(hello):
        raise Skip("no elfapps/hello.elf in the build")
    import sys
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    import mkupdate
    root = ctx.artifact("ota-www")
    shutil.rmtree(root, ignore_errors=True)
    os.makedirs(root)
    # an OS package with another build id than the running kernel
    with open(os.path.join(ctx.build_dir, "kernel8.img"), "rb") as f:
        img = bytearray(f.read())
    m = mkupdate.MARKER_RX.search(img)
    img[m.start() + 10:m.start() + 26] = b"0123456789abcdef"
    k2 = os.path.join(root, "kernel8-other.img")
    with open(k2, "wb") as f:
        f.write(img)
    czu = os.path.join(root, "cardputeros-ota-update.czu")
    probe = os.path.join(ctx.build_dir, "gen", "lib_tamago", "probe.bin")        # an --oxide kernel comes with its compiler
    mkupdate.make_package(k2, czu, probe=probe if os.path.exists(probe) and mkupdate.compiler_id(bytes(img))[0] == 2 else None)
    os.unlink(k2)
    shutil.copy(hello, os.path.join(root, "hello.elf"))
    idx = os.path.join(root, "cardputeros-index.txt")
    mkupdate.make_index(idx, czu, [os.path.join(root, "hello.elf")])
    srv = _http_server(root)
    url = f"http://10.0.2.2:{srv.server_address[1]}/cardputeros-index.txt"
    sd = ctx.sd_image("ota", settings=[f"update.url={url}"])
    g = _net_session(ctx, "ota", sd=sd)
    try:
        check(_wait_ip(ctx, g), "no DHCP lease")
        out = g.cmd("update online", timeout=30, expect=r"app hello.*\n|cannot get")
        check("plain http" in out, f"no warning about http: {out!r}")
        check(re.search(r"online:\s+CardputerOS [\d.]+, build 0123456789abcdef, \d+ KiB -> ", out), f"OS: {out!r}")
        check(re.search(r"^app hello\s+Hello\s+installed", out, re.M), f"hello not 'installed': {out!r}")
        g.cmd("rm /sd/apps/hello.elf")
        g.cmd("elf scan")
        out = g.cmd("pkg", timeout=30, expect=r"hello\s.*\n|cannot get")
        check(re.search(r"^hello\s+Hello\s+\d+ KiB\s+not installed", out, re.M), f"pkg list: {out!r}")
        out = g.cmd("pkg install hello", timeout=60, expect=r"hello: installed|pkg: ")
        check("hello: installed" in out, f"pkg install: {out!r}")
        out = g.cmd("elf")
        check(re.search(r"^hello\s+Hello\s+/sd/apps/hello\.elf", out, re.M), f"elf after install: {out!r}")
        out = g.cmd("pkg remove hello", timeout=30, expect=r"hello: removed|pkg: ")
        check("hello: removed" in out and "hello.elf" not in g.cmd("ls /sd/apps"), f"pkg remove: {out!r}")
        out = g.cmd("update fetch", timeout=120, expect=r"saved .*\n|update: ")
        check("saved /sd/update/cardputeros-ota-update.czu (size and SHA-256 checked)" in out, f"fetch: {out!r}")
        out = g.cmd("update check", timeout=30)
        check("0123456789abcdef" in out, f"update check does not see the fetched package: {out!r}")
        out = g.cmd("update fetch", timeout=60, expect=r"saved .*\n|update: ")
        check("downloading" not in out and "saved" in out, f"second fetch downloaded again: {out!r}")
        # a file that does not match the index
        with open(os.path.join(root, "hello.elf"), "r+b") as f:
            f.seek(100)
            b = f.read(1)
            f.seek(100)
            f.write(bytes([b[0] ^ 0xFF]))
        out = g.cmd("pkg install hello", timeout=60, expect=r"SHA-256|installed|pkg: ")
        check("does not match its SHA-256" in out, f"tampered app accepted: {out!r}")
        ls = g.cmd("ls /sd/apps")
        check("hello.elf" not in ls, f"a tampered download was left behind: {ls!r}")
        srv.shutdown()
        srv.server_close()
        out = g.cmd("pkg", timeout=60, expect=r"cannot get the index")
        check("cannot get the index" in out, f"no error without a server: {out!r}")
    finally:
        g.stop()
        srv.server_close()
    return "online list, fetch (+ cached), install, remove, SHA-256 mismatch, no server"


@test("sftp", "ssh", slow=True)
def ssh_sftp(ctx):
    """Host OpenSSH sftp and scp (SFTP mode and classic -O) copy files to and from the guest's /sd."""
    _need_net(ctx)
    ctx.require_symbols("ssh_sftp_serve", what="sftp server")
    for tool in ("ssh", "ssh-keygen", "sftp", "scp"):
        if not shutil.which(tool):
            raise Skip(f"host has no {tool}")
    kdir = ctx.artifact("sftp")
    os.makedirs(kdir, exist_ok=True)
    key = os.path.join(kdir, "id_ed25519")
    if not os.path.exists(key):
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "cz-itest", "-f", key], check=True)
    sd = ctx.sd_image("sftp", authorized_keys=key + ".pub", settings=["ssh.enabled=1"])
    g = _net_session(ctx, "ssh-sftp", sd=sd)
    port = _ssh_port(ctx, g)
    data = os.urandom(700_000)
    up = os.path.join(kdir, "up.bin")
    with open(up, "wb") as f:
        f.write(data)
    opts = ["-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null", "-o", "ConnectTimeout=10",
            "-o", "LogLevel=ERROR", "-o", "BatchMode=yes", "-i", key]
    steps = []
    try:
        check(_wait_ip(ctx, g), "no DHCP lease")
        t0 = time.time()
        while time.time() - t0 < 10 and not _port_open(port):
            time.sleep(0.5)
        check(_port_open(port), f"nothing listens on host port {port} (forward to guest :22)")

        def run(argv, inp=None):
            r = subprocess.run(argv, input=inp, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                               timeout=90)
            return r.returncode, r.stdout

        batch = (f"pwd\nmkdir itest\nput {up} itest/up.bin\nls -l itest\n"
                 f"get itest/up.bin {kdir}/back.bin\nrename itest/up.bin itest/moved.bin\n")
        rc, out = run(["sftp", "-P", str(port)] + opts + ["-b", "-", "cardputer@127.0.0.1"], batch)
        check(rc == 0, f"sftp batch failed (rc={rc}): {out[-400:]!r}")
        check("Remote working directory: /sd" in out, f"sftp did not start in /sd: {out[-300:]!r}")
        with open(os.path.join(kdir, "back.bin"), "rb") as f:
            check(f.read() == data, "sftp get returned other bytes than were put")
        steps.append("sftp put/get/rename 700 KB")
        for mode in ([], ["-O"]):
            name = "classic" if mode else "sftp"
            back = os.path.join(kdir, f"scp-{name}.bin")
            rc, out = run(["scp", "-q", "-P", str(port)] + mode + opts + [up, f"cardputer@127.0.0.1:/sd/itest/{name}.bin"])
            check(rc == 0, f"scp {name} upload failed (rc={rc}): {out[-300:]!r}")
            rc, out = run(["scp", "-q", "-P", str(port)] + mode + opts + [f"cardputer@127.0.0.1:/sd/itest/{name}.bin", back])
            check(rc == 0, f"scp {name} download failed (rc={rc}): {out[-300:]!r}")
            with open(back, "rb") as f:
                check(f.read() == data, f"scp {name}: downloaded bytes differ")
            steps.append(f"scp ({name})")
        g.serial("ls -l /sd/itest\n")
        check(g.wait(r"moved\.bin", 10), "the uploaded files are not in /sd/itest on the guest")
    finally:
        g.stop()
    return ", ".join(steps)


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
