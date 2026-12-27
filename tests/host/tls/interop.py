#!/usr/bin/env python3
"""net/tls (host build) against OpenSSL's s_server and Python's ssl/http.server on the loopback:
  interop.py BIN_DIR   (run.sh does it)"""
import hashlib
import json
import os
import re
import socket
import ssl
import subprocess
import sys
import threading
import time
import urllib.parse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import httpd

OUT = os.path.abspath(sys.argv[1])
BIN, PKI = os.path.join(OUT, "host_http"), os.path.join(OUT, "pki")
ENV = dict(os.environ, CZ_SD=os.path.join(PKI, "sd"), UBSAN_OPTIONS="halt_on_error=1")
passed, failed = 0, 0


def check(name, ok, info=""):
    global passed, failed
    passed += bool(ok)
    failed += not ok
    if not ok:
        print(f"  FAIL {name}: {str(info)[:700]}")


def run(*args, timeout=60):
    r = subprocess.run([BIN, *map(str, args)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=ENV, timeout=timeout)
    out = r.stdout.decode("latin-1")
    if b"Sanitizer" in r.stderr or b"runtime error" in r.stderr:
        check("sanitizer", False, r.stderr.decode()[:3000])
    return out


def results(out):
    rs = []
    for m in re.finditer(r"r=(-?\d+) status=(\d+) reused=(\d) conn=(\d+) len=(-?\d+) type=(.*?) final=(.*?) sha=(\w+) err=(.*?)\|", out, re.S):
        rs.append(dict(r=int(m[1]), status=int(m[2]), reused=int(m[3]), conn=int(m[4]), len=int(m[5]), type=m[6],
                       final=m[7], sha=m[8], err=m[9]))
    return rs


def http(*args, **kw):
    return results(run(*args, **kw))


def sha(b):
    return hashlib.sha256(b).hexdigest()[:16]


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class SServer:
    """openssl s_server on a free port"""

    def __init__(self, cert, *args, stdin=False):
        self.port = free_port()
        self.p = subprocess.Popen(["openssl", "s_server", "-accept", f"127.0.0.1:{self.port}", "-cert", f"{PKI}/{cert}.pem",
                                   "-key", f"{PKI}/{cert}.key", *args], stdin=subprocess.PIPE if stdin else subprocess.DEVNULL,
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        for _ in range(100):
            line = self.p.stdout.readline()
            if b"ACCEPT" in line or not line:
                break
        if not stdin:
            threading.Thread(target=self.p.stdout.read, daemon=True).start()

    def __enter__(self):
        return self

    def __exit__(self, *a):
        self.p.kill()
        self.p.wait()


# ---- handshakes ---------------------------------------------------------------------------
def tls_matrix():
    for suite in ("TLS_AES_128_GCM_SHA256", "TLS_AES_256_GCM_SHA384", "TLS_CHACHA20_POLY1305_SHA256"):
        for cert, group, curve in (("p256", "X25519", "X25519"), ("rsa", "P-256", "P-256"), ("p384", "P-384", "P-384"),
                                   ("p521", "P-521", "P-521"), ("rsa2049", "X448:P-256", "P-256")):
            with SServer(cert, "-tls1_3", "-ciphersuites", suite, "-groups", group, "-rev") as s:
                out = run("tls", "-n", 30, f"127.0.0.1:{s.port}")
                check(f"1.3 {suite} {cert} {group}", f"ver=0304 suite={suite} curve={curve} verified=1 peer=CN={cert}, O=net-tls|"
                      in out and "lines=30" in out, out)
    # TLS 1.2: the same connection goes on with BearSSL
    for cert, cipher, curve in (("p256", "ECDHE-ECDSA-CHACHA20-POLY1305", "X25519"), ("rsa", "ECDHE-RSA-AES256-GCM-SHA384", "P-256"),
                                ("rsa", "ECDHE-RSA-AES128-SHA", "P-384"), ("rsa", "AES128-GCM-SHA256", ""),
                                ("rsa", "AES256-SHA256", ""), ("p384", "ECDHE-ECDSA-AES128-GCM-SHA256", "P-521")):
        with SServer(cert, "-tls1_2", "-cipher", cipher + ":@SECLEVEL=0", *(["-groups", curve] if curve else []), "-rev") as s:
            for flag in ((), ("-2",)):
                out = run("tls", *flag, "-n", 30, f"127.0.0.1:{s.port}")
                check(f"1.2 {cipher} {flag}", f"ver=0303 suite={cipher if curve else 'RSA-' + cipher} " in out and
                      f"curve={curve} " in out and "verified=1" in out and "conn=1" in out and "lines=30" in out, out)
            out = run("tls", "-3", f"127.0.0.1:{s.port}")
            check(f"1.2 server with -3 {cipher}", "r=-" in out and "err=" in out, out)
    with SServer("p256", "-rev") as s:                        # both
        out = run("tls", "-n", 5, f"127.0.0.1:{s.port}")
        check("both versions: 1.3", "ver=0304" in out and "lines=5" in out, out)
        out = run("tls", "-2", "-n", 5, f"127.0.0.1:{s.port}")
        check("both versions with -2", "ver=0303" in out and "lines=5" in out, out)
    with SServer("rsa", "-tls1_3", "-verify", "1", "-rev") as s:
        out = run("tls", "-n", 5, f"127.0.0.1:{s.port}")
        check("client certificate asked for", "ver=0304" in out and "lines=5" in out, out)
    with SServer("rsa", "-tls1_2", "-verify", "1", "-rev") as s:
        out = run("tls", "-n", 5, f"127.0.0.1:{s.port}")
        check("client certificate asked for (1.2)", "ver=0303" in out and "lines=5" in out, out)
    with SServer("rsa", "-tls1_3", "-Verify", "1", "-verify_return_error", "-rev") as s:
        out = run("tls", "-n", 5, f"127.0.0.1:{s.port}")
        check("client certificate required", "lines=0" in out and "certificate required" in out, out)
    with SServer("rsa", "-tls1_3", "-stateless", "-rev") as s:
        out = run("tls", "-n", 5, f"127.0.0.1:{s.port}")
        check("cookie (stateless HelloRetryRequest)", "ver=0304" in out and "lines=5" in out, out)
    with SServer("p256", "-tls1_3", "-record_padding", "512", "-split_send_frag", "600", "-max_send_frag", "600", "-rev") as s:
        out = run("tls", "-n", 20, f"127.0.0.1:{s.port}")
        check("record padding, small records", "ver=0304" in out and "lines=20" in out, out)


def key_update():
    with SServer("p256", "-tls1_3", stdin=True) as s:
        c = subprocess.Popen([BIN, "tls", "-r", "30", f"127.0.0.1:{s.port}"], env=ENV, stdout=subprocess.PIPE)
        time.sleep(0.7)
        for cmd in (b"first one\n", b"K\n", b"second 1.\n", b"k\n", b"third one\n"):
            s.p.stdin.write(cmd)
            s.p.stdin.flush()
            time.sleep(0.2)
        out = c.communicate(timeout=20)[0].decode()
        time.sleep(0.3)
        s.p.kill()
        srv = s.p.stdout.read().decode("latin-1")
        check("KeyUpdate from OpenSSL", "first one\nsecond 1.\nthird one\n" in out and "done" in srv, (out, srv[-500:]))


def certificates():
    with SServer("p256", "-rev") as s:
        p = s.port
        check("IP address", "verified=1" in run("tls", f"127.0.0.1:{p}"))
        check("name", "verified=1" in run("tls", f"server.example:{p}"))
        check("wildcard", "verified=1" in run("tls", f"a.wild.example:{p}"))
        for v in ("-2", "-3"):
            check("wrong name", "another server name" in run("tls", v, f"other.example:{p}"), run("tls", v, f"other.example:{p}"))
            check("wildcard depth", "another server name" in run("tls", v, f"a.b.wild.example:{p}"))
            check("expired", "expired" in run("tls", v, "-clock", 10 * 86400, f"server.example:{p}"))
            check("not yet valid", "expired or not yet" in run("tls", v, "-clock", -10 * 86400, f"server.example:{p}"))
            check("-k", "verified=0" in run("tls", v, "-k", f"other.example:{p}"))
    with SServer("dnsip", "-rev") as s:
        check("address as a DNS name", "another server name" in run("tls", f"127.0.0.1:{s.port}"))
    alone = os.path.join(OUT, "nosd")
    os.makedirs(os.path.join(alone, "system/certs"), exist_ok=True)
    subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes", "-keyout",
                    "/dev/null", "-out", alone + "/system/certs/x.pem", "-subj", "/CN=net-tls test CA", "-days", "2"],
                   stderr=subprocess.DEVNULL, check=True)
    with SServer("p256", "-rev") as s:
        old, ENV["CZ_SD"] = ENV["CZ_SD"], alone
        for v in ("-2", "-3"):                                # a CA of the same name with another key
            out = run("tls", v, f"server.example:{s.port}")
            check("unknown CA", "r=-201" in out and ("not trusted" in out or "signature" in out), out)
        ENV["CZ_SD"] = old


class Raw:
    """One canned answer per connection: bytes, None (silence) or a port to forward to."""

    def __init__(self, *answers):
        self.s = socket.create_server(("127.0.0.1", 0))
        self.port = self.s.getsockname()[1]
        self.answers = answers
        threading.Thread(target=self.loop, daemon=True).start()

    def loop(self):
        for a in self.answers:
            c, _ = self.s.accept()
            if isinstance(a, int):
                d = socket.create_connection(("127.0.0.1", a))
                for x, y in ((c, d), (d, c)):
                    threading.Thread(target=self.pump, args=(x, y), daemon=True).start()
                continue
            c.recv(4096)
            if a is None:
                self.keep = c
                continue
            c.sendall(a)
            time.sleep(0.1)
            c.close()

    @staticmethod
    def pump(x, y):
        try:
            while b := x.recv(65536):
                y.sendall(b)
            y.shutdown(socket.SHUT_WR)
        except OSError:
            pass


def odd_servers():
    alert70 = b"\x15\3\1\0\2\2\x46"
    with SServer("p256", "-tls1_2", "-rev") as s:
        r = Raw(alert70, s.port)
        out = run("tls", "-n", 5, f"127.0.0.1:{r.port}")
        check("protocol_version alert: again with 1.2", "ver=0303" in out and "conn=2" in out and "lines=5" in out, out)
    with SServer("p256", "-rev") as s:
        out = run("tls", f"127.0.0.1:{Raw(alert70, s.port).port}")
        check("forged protocol_version alert", "downgrade detected" in out, out)
    # a TLS 1.2 server that insists on RSA-PSS as long as it is offered: the second hello does not
    with SServer("rsa", "-tls1_2", "-cipher", "ECDHE-RSA-AES128-GCM-SHA256", "-serverpref", "-sigalgs",
                 "rsa_pss_rsae_sha256:rsa_pkcs1_sha256", "-rev") as s:
        out = run("tls", "-n", 5, f"127.0.0.1:{s.port}")
        check("PSS in TLS 1.2: again without", "ver=0303" in out and "conn=2" in out and "lines=5" in out, out)
    with SServer("p256", "-rev") as s:
        out = run("tls", f"127.0.0.1:{Raw(alert70, s.port).port}")
        check("forged protocol_version alert", "downgrade detected" in out, out)
    out = run("tls", f"127.0.0.1:{Raw(alert70, alert70, alert70).port}")
    check("protocol_version twice", "protocol version" in out, out)
    out = run("tls", f"127.0.0.1:{Raw(bytes.fromhex('15030300020228'), alert70).port}")
    check("handshake_failure: no second try", "handshake failure" in out, out)
    out = run("tls", f"127.0.0.1:{Raw(b'HTTP/1.1 400 Bad Request' + bytes(20)).port}")
    check("not TLS", "does not speak TLS" in out, out)
    out = run("tls", f"127.0.0.1:{Raw(b'').port}")
    check("closed", "closed the connection during the handshake" in out, out)
    t = time.time()
    silent = Raw(None)
    out = run("tls", "-T", 700, f"127.0.0.1:{silent.port}")
    check("silent", "timed out" in out and time.time() - t < 5, out)


# ---- HTTP -----------------------------------------------------------------------------------
def http_tests(base, srv, other, tls):
    get = lambda *a, **k: http(*a, **k)
    for path in ("/len", "/chunked", "/eof"):
        for n in (0, 1, 4096, 300000):
            r = get(f"{base}{path}?n={n}")[0]
            check(f"{path} {n}", r["r"] == n and r["sha"] == sha(httpd.pattern(n)) and r["status"] == 200, r)
    # kept connections
    rs = get(*[f"{base}/{p}" for p in ("len?n=5", "chunked?n=70000", "echo", "status?code=404", "redirect?to=/len", "len")])
    check("one connection for six requests", rs[-1]["conn"] == rs[0]["conn"] and [r["reused"] for r in rs] == [0, 1, 1, 1, 1, 1], rs)
    check("404", rs[3]["r"] == -71 and rs[3]["err"] == "HTTP 404" and rs[3]["status"] == 404, rs[3])
    rs = get("-1", f"{base}/len", f"{base}/len", f"{base}/close", f"{base}/len", f"{base}/eof", f"{base}/len")
    check("no keep-alive, close, eof", [r["reused"] for r in rs] == [0, 0, 1, 0, 1, 0], rs)
    rs = get(f"{base}/drop", "-sleep", 300, f"{base}/len")
    check("closed while idle", rs[1]["reused"] == 0 and rs[1]["r"] == 1000, rs)
    rs = get(f"{base}/once", f"{base}/len")
    check("dead connection: GET repeated", rs[1]["r"] == 1000 and rs[1]["conn"] == rs[0]["conn"] + 1 and not rs[1]["reused"], rs)
    before = len(srv.log)
    rs = get(f"{base}/once", "-d", "x=1", f"{base}/echo")
    check("dead connection: POST not repeated", rs[1]["r"] < 0 and rs[1]["conn"] == rs[0]["conn"] and len(srv.log) == before + 1, rs)
    rs = get(f"{base}/once", "-X", "PUT", "-cb", 20000, f"{base}/echo")
    check("dead connection: PUT repeated with its body", rs[1]["r"] > 0 and rs[1]["conn"] == rs[0]["conn"] + 1, rs)
    rs = get(f"{base}/once", "-X", "PUT", "-cbn", 20000, f"{base}/echo")
    check("dead connection: a body that cannot be repeated", rs[1]["r"] < 0 and "twice" in rs[1]["err"], rs)
    rs = get(f"{base}/len", f"{other}/len", f"{base}/len", f"{other}/len")
    check("two origins, two connections", rs[-1]["conn"] == rs[1]["conn"] and rs[2]["reused"] and rs[3]["reused"], rs)
    if tls:
        rs = get(f"{base}/len", "-k", f"{base}/len", f"{base}/len", "-reload", f"{base}/len")
        check("-k has its own connection; tls ca reload closes them", [r["reused"] for r in rs] == [0, 0, 1, 0], rs)

    # methods and bodies
    def echo(*a):
        out = run("-p", *a)
        try:
            return json.loads(out[:out.index("\nr=")])
        except ValueError:
            return {"method": "?", "len": -1, "sha": "", "headers": {}, "out": out}
    e = echo(f"{base}/echo?q=a%20b&c#frag")
    check("GET", e["method"] == "GET" and e["path"] == "/echo?q=a%20b&c" and "content-length" not in e["headers"], e)
    check("default headers", e["headers"].get("user-agent") == "CardputerOS/test" and e["headers"].get("accept-encoding") ==
          "identity" and e["headers"].get("host") == urllib.parse.urlsplit(base).netloc, e)
    e = echo("-d", "a=1&b=2", f"{base}/echo")
    check("POST", e["method"] == "POST" and e["len"] == 7 and e["sha"] == sha(b"a=1&b=2"), e)
    for m in ("PUT", "PATCH", "DELETE", "QUERY"):
        e = echo("-X", m, "-d", "body", "-H", "Content-Type: text/x", f"{base}/echo")
        check(m, e["method"] == m and e["len"] == 4 and e["headers"].get("content-type") == "text/x", e)
    e = echo("-X", "POST", f"{base}/echo")
    check("POST without a body", e["len"] == 0 and e["headers"].get("content-length") == "0", e)
    f = os.path.join(OUT, "upload.bin")
    data = os.urandom(300001)
    open(f, "wb").write(data)
    e = echo("-X", "PUT", "-f", f, f"{base}/echo")
    check("PUT a file", e["len"] == len(data) and e["sha"] == sha(data), e)
    data = bytes(97 + i % 26 for i in range(123456))
    e = echo("-cb", len(data), f"{base}/echo")
    check("callback, chunked", e["sha"] == sha(data) and e["headers"].get("transfer-encoding") == "chunked", e)
    e = echo("-cbn", len(data), f"{base}/echo")
    check("callback, known size", e["sha"] == sha(data) and e["headers"].get("content-length") == str(len(data)), e)
    r = get("-f", "/nonexistent", f"{base}/echo")[0]
    check("missing body file", r["r"] < 0 and "cannot open" in r["err"], r)
    r = get("-X", "GET /x HTTP/1.1\r\nEvil: 1", f"{base}/echo")[0]
    check("method injection", r["r"] == -22, r)
    e = echo("-H", "X-A: 1\r\nX-B: 2", "-H", "Content-Length: 99", "-H", "User-Agent: me", "-H", "\r\n\r\nGET /evil", f"{base}/echo")
    check("headers", e["headers"].get("x-a") == "1" and e["headers"].get("x-b") == "2" and e["headers"].get("user-agent") == "me"
          and "content-length" not in e["headers"], e)
    rs = get("-X", "HEAD", f"{base}/len?n=777", f"{base}/len")
    check("HEAD", rs[0]["r"] == 0 and rs[0]["len"] == 777 and rs[1]["reused"] == 1, rs)
    rs = get("-e", f"{base}/status?code=500", "-X", "DELETE", f"{base}/status?code=204", f"{base}/len")
    check("error body, 204", rs[0]["r"] == 14 and rs[0]["status"] == 500 and rs[1]["r"] == 0 and rs[2]["reused"] == 1, rs)
    out = run("-i", f"{base}/echo")
    check("response headers", "Content-Type: application/json ;" in out and "X-Conn: " in out, out)
    rs = get(f"{base}/interim", f"{base}/len")
    check("100 and 103", rs[0]["r"] == 5 and rs[1]["reused"], rs)

    # redirects
    for code, m, want, blen in ((301, "POST", "GET", 0), (302, "POST", "GET", 0), (303, "POST", "GET", 0), (307, "POST", "POST", 3),
                                (308, "POST", "POST", 3), (302, "PUT", "PUT", 3), (303, "PUT", "GET", 0), (301, "DELETE", "DELETE", 3)):
        e = echo("-X", m, "-d", "abc", f"{base}/redirect?code={code}&to=/echo")
        check(f"{code} after {m}", e["method"] == want and e["len"] == blen and
              ("content-type" in e["headers"]) == (blen > 0), e)
    rs = get("-X", "HEAD", f"{base}/redirect?code=303&to=/len%3Fn=9")
    check("HEAD stays HEAD", rs[0]["len"] == 9 and rs[0]["r"] == 0 and srv.log[-1].startswith("HEAD"), (rs, srv.log[-1]))
    e = echo("-cb", 9000, f"{base}/redirect?code=307&to=/echo")
    check("307 with a callback body", e["len"] == 9000, e)
    secrets = ("-H", "Authorization: Bearer x", "-H", "Cookie: a=b", "-H", "X-Keep: 1")
    e = echo(*secrets, f"{base}/redirect?to=/echo")
    check("same origin keeps the credentials", "authorization" in e["headers"] and "cookie" in e["headers"], e)
    to = urllib.parse.quote(other + "/echo", safe="")
    e = echo(*secrets, "-H", "Host: spoof.example", f"{base}/redirect?to={to}")
    check("another origin does not get them", "authorization" not in e["headers"] and "cookie" not in e["headers"] and
          e["headers"].get("x-keep") == "1" and e["headers"].get("host") == urllib.parse.urlsplit(other).netloc, e)
    back = urllib.parse.quote(f"{other}/redirect?to=" + urllib.parse.quote(base + "/echo", safe=""), safe="")
    e = echo(*secrets, f"{base}/redirect?to={back}")
    check("nor does the first one after a detour", "authorization" not in e["headers"], e)
    r = get(f"{base}/loop")[0]
    check("redirect loop", r["r"] == -71 and "redirects" in r["err"], r)
    for to in ("ftp://x/", "//", "http://a@b/", "http://h:99999/", "/&pad=2040"):
        r = get(f"{base}/redirect?to={to if '&' in to else urllib.parse.quote(to, safe='')}")[0]
        check(f"bad redirect {to[:20]}", r["r"] < 0 and "bad redirect" in r["err"], r)
    r = get("-R", f"{base}/redirect?to=/len")[0]
    check("redirect not followed", r["status"] == 302 and r["err"] == "HTTP 302", r)
    r = get(f"{base}/redirect?to=len%3Fn=33")[0]
    check("relative redirect", r["r"] == 33 and r["final"].endswith("/len?n=33"), r)

    # content codings
    for p in ("/gzip", "/deflate", "/rawdeflate", "/zmember"):
        for n in (0, 1, 200000):
            for c in ("", "&chunked=1"):
                rs = get("-z", f"{base}{p}?n={n}{c}", f"{base}/len")
                check(f"{p} {n} {c}", rs[0]["r"] == n and rs[0]["sha"] == sha(httpd.pattern(n)) and rs[1]["reused"], rs)
    e = echo("-z", f"{base}/echo")
    check("Accept-Encoding", e["headers"].get("accept-encoding") == "gzip, deflate", e)
    import gzip
    r = get(f"{base}/gzip?n=5000&force=1")[0]
    check("not asked for: as it is", r["sha"] == sha(gzip.compress(httpd.pattern(5000))) or 0 < r["r"] < 5000, r)
    r = get("-z", f"{base}/emptygzip")[0]
    check("empty body labelled gzip", r["r"] == 0, r)
    r = get("-z", f"{base}/br")[0]
    check("unknown coding", r["r"] < 0 and "content encoding" in r["err"], r)
    for q, why in (("cut=4", "early"), ("cut=100", "early"), ("bad=1", "checksum")):
        r = get("-z", f"{base}/gzip?n=300000&{q}")[0]
        check(f"damaged gzip {q}", r["r"] == -71 and why in r["err"], r)
    r = get("-z", "-m", 200000, f"{base}/bomb?n=50")[0]
    check("bomb with a limit", r["r"] == -28 and "larger than" in r["err"], r)
    r = get("-z", "-stop", 100000, f"{base}/bomb?n=50")[0]
    check("bomb, the receiver stops", r["r"] == -125, r)
    r = get("-m", 999, f"{base}/len")[0]
    check("limit without compression", r["r"] == -28, r)
    f = os.path.join(OUT, "download.bin")
    r = get("-z", "-o", f, f"{base}/gzip?n=100000")[0]
    check("to a file", r["r"] == 100000 and open(f, "rb").read() == httpd.pattern(100000) and not os.path.exists(f + ".part"), r)
    os.unlink(f)
    r = get("-o", f, f"{base}/status?code=404")[0]
    check("no file on an error", r["r"] < 0 and not os.path.exists(f) and not os.path.exists(f + ".part"), r)

    # timeouts and refusals
    r = get("-t", 400, f"{base}/slow?s=2")[0]
    check("timeout", r["r"] == -110 and "timed out" in r["err"], r)
    r = get("-e", "-X", "POST", "-cb", 3000, f"{base}/refuse")[0]
    check("413 instead of reading the body", r["status"] == 413, r)


def broken_responses(base):
    raw = lambda s: http("-e", f"{base}/raw?b=" + urllib.parse.quote(s, safe=""))[0]
    H = "HTTP/1.1 200 OK\r\n"
    for name, s, want in (
            ("not HTTP", "hello\r\n\r\n", -71), ("status 99", "HTTP/1.1 099 x\r\n\r\n", -71), ("status 2000", "HTTP/1.1 2000 x\r\n\r\n", -71),
            ("cut head", H + "Content-Le", -71), ("cut body", H + "Content-Length: 10\r\n\r\nabc", -71),
            ("negative length", H + "Content-Length: -1\r\n\r\nabc", -71), ("length list", H + "Content-Length: 3, 4\r\n\r\nabc", -71),
            ("two lengths", H + "Content-Length: 3\r\nContent-Length: 4\r\n\r\nabcd", -71),
            ("same length twice", H + "Content-Length: 3\r\nContent-Length: 3\r\n\r\nabc", 3),
            ("huge length", H + "Content-Length: 99999999999999999999\r\n\r\nabc", -71),
            ("other coding", H + "Transfer-Encoding: gzip, chunked\r\n\r\n0\r\n\r\n", -71),
            ("chunked and length", H + "Content-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n0\r\n\r\n", 3),
            ("chunk size", H + "Transfer-Encoding: chunked\r\n\r\nxyz\r\n", -71), ("empty chunk size", H + "Transfer-Encoding: chunked\r\n\r\n\r\n", -71),
            ("huge chunk", H + "Transfer-Encoding: chunked\r\n\r\nffffffffffffffffff\r\n", -71),
            ("chunk too long", H + "Transfer-Encoding: chunked\r\n\r\n3\r\nabcd\r\n0\r\n\r\n", -71),
            ("cut chunks", H + "Transfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n", -71), ("switching protocols", "HTTP/1.1 101 x\r\n\r\n", -71),
            ("HTTP/1.0 to the end", "HTTP/1.0 200 OK\r\n\r\nabcd", 4), ("bare line feeds", "HTTP/1.1 200 OK\nContent-Length: 2\n\nab", 2),
            ("endless interim", "HTTP/1.1 100 x\r\n\r\n" * 50, -71)):
        r = raw(s)
        check(f"broken response: {name}", r["r"] == want, r)

    class Flood(Raw):
        pass
    r = http(f"http://127.0.0.1:{Flood(H.encode() + b'X: ' + b'a' * 200000).port}/")[0]
    check("endless header line", r["r"] == -71 and "too large" in r["err"], r)
    r = http(f"http://127.0.0.1:{Flood(H.encode() + b'X: abcdefgh' * 1 + b'' + (b'Y: abcdefgh' + bytes([13, 10])) * 20000).port}/")[0]
    check("endless headers", r["r"] == -71 and "too large" in r["err"], r)
    for u in ("ftp://x/", "http:///", "http://a b/", "http://u:p@h/", "http://h:x/", "http://h:0/", "http://[::1/", "http://h/\r\nX: y", "h"):
        r = http(u)[0]
        check(f"bad URL {u!r}", r["r"] == -22 and "bad URL" in r["err"], r)


def main():
    t0 = time.time()
    tls_matrix()
    key_update()
    certificates()
    odd_servers()
    print(f"  tls: {passed} ok so far ({time.time() - t0:.0f} s)")
    V = ssl.TLSVersion
    ctx = lambda cert, **k: httpd.tls_context(f"{PKI}/{cert}.pem", f"{PKI}/{cert}.key", **k)
    plain, plain2 = httpd.Server(), httpd.Server()
    s13 = httpd.Server(ctx("p256", lo=V.TLSv1_3))
    s12 = httpd.Server(ctx("rsa", hi=V.TLSv1_2))
    hrr = httpd.Server(ctx("rsa", lo=V.TLSv1_3, curve="prime256v1", ask_client=True))
    jobs = [(f"http://127.0.0.1:{plain.port}", plain, f"http://127.0.0.1:{plain2.port}", False),
            (f"https://127.0.0.1:{s13.port}", s13, f"http://127.0.0.1:{plain2.port}", True),
            (f"https://server.example:{s12.port}", s12, f"https://127.0.0.1:{s13.port}", True),
            (f"https://127.0.0.1:{hrr.port}", hrr, f"https://127.0.0.1:{s12.port}", True)]
    for j in jobs:                       # one after the other: the servers count requests
        http_tests(*j)
    broken_responses(f"http://127.0.0.1:{plain.port}")
    broken_responses(f"https://127.0.0.1:{s13.port}")
    # a host that needs the TLS 1.2 hello (2 connections) is remembered (1) until it learns TLS 1.3 (2)
    both = httpd.Server(ctx("p256"))
    r = Raw(s12.port, s12.port, s12.port, both.port, both.port, both.port)
    rs = http(*["-1", f"https://127.0.0.1:{r.port}/len"] * 4)
    check("remembered TLS 1.2 host", [x["conn"] for x in rs] == [2, 3, 5, 6] and all(x["r"] == 1000 for x in rs), rs)
    v6 = httpd.Server(ctx("p256"), family=socket.AF_INET6)
    r = http(f"https://[::1]:{v6.port}/len")[0]
    check("IPv6 literal, address in the certificate", r["r"] == 1000, r)
    out = run("-p", f"https://[::1]:{v6.port}/echo")
    check("IPv6 Host header", f'"host": "[::1]:{v6.port}"' in out, out)
    print(f"interop: {passed} passed, {failed} failed ({time.time() - t0:.0f} s)")
    return failed != 0


sys.exit(main())
