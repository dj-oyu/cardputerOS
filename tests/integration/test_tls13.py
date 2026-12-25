"""TLS 1.3 and the HTTP client in the emulator, against Python's ssl on the host (the server and
the certificates of tests/host/tls, which has the detailed tests)."""
import hashlib
import os
import re
import shutil
import ssl
import subprocess
import sys
import time

from czlib import ROOT, test, check, Skip
from test_net import _net_session, _wait_ip

HOST_TLS = os.path.join(ROOT, "tests", "host", "tls")
sys.path.insert(0, HOST_TLS)
import httpd  # noqa: E402

HOST = "10.0.2.2"


def _sha(n):
    """what /echo says about an uploaded httpd.pattern(n)"""
    return hashlib.sha256(httpd.pattern(n)).hexdigest()[:16]


def _setup(ctx, name):
    ctx.require_symbols("cz_tls_connect", "cz_http_request", what="TLS 1.3 / HTTP client")
    if not shutil.which("openssl"):
        raise Skip("host has no openssl")
    pki = ctx.artifact(f"{name}-pki")
    subprocess.run(["sh", os.path.join(HOST_TLS, "pki.sh"), pki], check=True, env=dict(os.environ, CZ_TEST_SAN=f",IP:{HOST}"),
                   stdout=subprocess.DEVNULL)
    sd = ctx.sd_image(name, extra=[(os.path.join(pki, "ca.pem"), "system/certs/test-ca.pem")])

    def server(cert, **kw):
        return httpd.Server(httpd.tls_context(os.path.join(pki, cert + ".pem"), os.path.join(pki, cert + ".key"), **kw))
    g = _net_session(ctx, name, sd=sd)
    if not _wait_ip(ctx, g):
        g.stop()
        check(False, "no DHCP lease")
    return g, server


@test("tls13", "net", slow=True)
def net_tls13(ctx):
    """`tls` against servers with TLS 1.3 only, 1.2 only and both, P-256 only (HelloRetryRequest),
    ECDSA P-256/P-384 and RSA certificates: version, suite and curve; -2/-3; a wrong name is
    refused with both versions; 1 MB over HTTPS with TLS 1.3 comes and goes back intact."""
    g, server = _setup(ctx, "tls13")
    V = ssl.TLSVersion
    times = []
    try:
        for what, srv, flag, want in (
                ("1.3 only", server("p256", lo=V.TLSv1_3), "", r"TLS 1\.3  TLS_\w+  ECDHE X25519"),
                ("HRR", server("rsa", lo=V.TLSv1_3, curve="prime256v1"), "", r"TLS 1\.3  TLS_\w+  ECDHE P-256"),
                ("P-384", server("p384", lo=V.TLSv1_3, curve="secp384r1"), "", r"TLS 1\.3  TLS_\w+  ECDHE P-384"),
                ("client certificate asked for", server("rsa", ask_client=True), "", r"TLS 1\.3  "),
                ("1.2 only", server("p256", hi=V.TLSv1_2), "", r"TLS 1\.2  ECDHE-ECDSA-[\w-]+  X25519"),
                ("1.2 only, RSA", server("rsa", hi=V.TLSv1_2), "", r"TLS 1\.2  ECDHE-RSA-[\w-]+  X25519"),
                ("both, -2", server("p256"), "-2 ", r"TLS 1\.2  ")):
            out = g.cmd(f"tls {flag}{HOST}:{srv.port}", timeout=40, expect=r"verified.*\n|tls: .*\n")
            check(re.search(want, out) and "(certificate chain verified)" in out, f"{what}: {out!r}")
            times.append(f"{what} {re.search(r'(\d+) ms', out)[1]} ms")
        out = g.cmd(f"tls -3 {HOST}:{server('p256', hi=V.TLSv1_2).port}", timeout=30, expect=r"verified.*\n|tls: .*\n")
        check("verified" not in out, f"-3 against a 1.2 server: {out!r}")
        bad = server("wrong")
        for flag in ("-2", "-3"):
            out = g.cmd(f"tls {flag} {HOST}:{bad.port}", timeout=30, expect=r"verified.*\n|tls: .*\n")
            check("another server name" in out, f"wrong name {flag}: {out!r}")
        n = 1000003
        srv = server("rsa", lo=V.TLSv1_3)
        out = g.cmd(f"wget -O /sd/big.bin 'https://{HOST}:{srv.port}/len?n={n}'", timeout=90, expect=r"bytes in .*\n|wget: .*\n")
        check(f"{n} bytes" in out, f"wget: {out!r}")
        rate = re.search(r"(\d+) KiB/s", out)
        out = g.cmd(f"curl --data-binary @/sd/big.bin https://{HOST}:{srv.port}/echo", timeout=60, expect=r'"sha": "\w+"|curl: .*\n')
        check(_sha(n) in out and f'"len": {n}' in out, f"uploaded back: {out!r}")
    finally:
        g.stop()
    return "; ".join(times) + f"; {n} bytes intact" + (f" ({rate[1]} KiB/s)" if rate else "")


@test("http", "net", slow=True)
def net_http(ctx):
    """curl: methods, bodies (-d, --data-binary @file), headers, -I, -i, --compressed, redirects;
    requests share a kept connection; its thread sleeps while it waits (no wakeups) and
    closes it when the server does; a dead kept connection is replaced."""
    g, server = _setup(ctx, "http")
    srv, plain = server("p256"), httpd.Server()
    base, pbase = f"https://{HOST}:{srv.port}", f"http://{HOST}:{plain.port}"

    def curl(args, expect):
        out = g.cmd("curl " + args, timeout=30, expect=expect + r"|curl: .*\n")
        check(re.search(expect, out), f"curl {args}: {out!r}")
        return out
    try:
        curl(f"{base}/echo", r'"method": "GET"')
        out = curl(f"-d 'a=1&b=2' {base}/echo", r'"method": "POST".*"len": 7')
        check('"conn": 1,' in out and "x-www-form-urlencoded" in out, f"POST on the kept connection: {out!r}")
        g.cmd("echo -n hello > /sd/body.txt")
        curl(f"-X PUT --data-binary @/sd/body.txt -H 'Content-Type: text/x' -H 'X-One: 1' {base}/echo",
             r'"method": "PUT".*"len": 5.*"x-one": "1"')
        curl(f"-X DELETE {base}/echo", r'"method": "DELETE"')
        curl(f"-d abc '{base}/redirect?code=307&to=/echo'", r'"method": "POST".*"len": 3')
        curl(f"-d abc '{base}/redirect?code=302&to=/echo'", r'"method": "GET".*"len": 0')
        out = curl(f"-I '{base}/len?n=12345'", r"(?i)content-length: 12345")
        check("HTTP 200" in out, f"-I: {out!r}")
        curl(f"-i '{base}/len?n=5'", r"(?i)content-length: 5[\s\S]*01234")
        out = curl(f"--compressed '{base}/gzip?n=64&chunked=1'", r"0123456789abc.*-\+")
        out = curl(f"--compressed -o /sd/z.txt '{base}/gzip?n=200000'", r"200000")
        curl(f"--data-binary @/sd/z.txt {base}/echo", r'"len": 200000, "sha": "%s"' % _sha(200000))
        curl(f"'{base}/status?code=404'", r"the error page")
        check(srv.conns == 1, f"{srv.conns} connections for the HTTPS requests")

        # idle: the pool's thread is there, and nothing wakes for it
        check("http-idle" in g.cmd("ps"), "no http-idle thread while a connection is kept")
        g.cmd("wakeups")
        time.sleep(6)
        out = g.cmd("wakeups", timeout=10)
        check("http" not in out, f"the kept connection wakes the CPU: {out!r}")
        # the server closes: so does the pool
        curl(f"{pbase}/drop", r"first")
        curl(f"{pbase}/echo", r'"conn": 2,')
        curl(f"{pbase}/once", r"first")
        curl(f"{pbase}/echo", r'"conn": 3,')
        g.cmd("tls ca reload", timeout=15, expect=r"trust anchors")
        time.sleep(1)
        check("http-idle" not in g.cmd("ps"), "the pool's thread did not end")
    finally:
        g.stop()
    return f"methods, bodies, redirects, gzip; {len(srv.log)} HTTPS requests on one connection; idle without wakeups"
