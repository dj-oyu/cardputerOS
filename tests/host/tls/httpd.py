"""An HTTP/1.1 test server for net/tls (used by interop.py and tests/integration/test_tls13.py):
keep-alive, every body framing, content codings, redirects, broken responses."""
import gzip
import hashlib
import http.server
import json
import socket
import ssl
import threading
import time
import urllib.parse
import zlib


def pattern(n):
    line = b"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-+"
    return (line * (n // 64 + 1))[:n]


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    die = False

    def log_message(self, *a):
        pass

    def setup(self):
        super().setup()
        with self.server.lock:
            self.server.conns += 1
            self.conn_id = self.server.conns

    def handle_expect_100(self):
        return True

    def body(self):
        if "chunked" in self.headers.get("Transfer-Encoding", ""):
            out = b""
            while True:
                n = int(self.rfile.readline().split(b";")[0], 16)
                out += self.rfile.read(n)
                assert self.rfile.readline() == b"\r\n"
                if not n:
                    return out
        return self.rfile.read(int(self.headers.get("Content-Length", 0)))

    def send(self, data, status=200, headers=(), chunked=False, length=True, close=False):
        self.send_response(status)
        self.send_header("X-Conn", str(self.conn_id))
        for k, v in headers:
            self.send_header(k, v)
        if chunked:
            self.send_header("Transfer-Encoding", "chunked")
        elif length and status != 204:
            self.send_header("Content-Length", str(len(data)))
        if close:
            self.send_header("Connection", "close")
            self.close_connection = True
        self.end_headers()
        if self.command == "HEAD" or status == 204:
            return
        if chunked:
            i = 0
            for n in [1, 5, 700, 4096, 9000] * 100000:
                if i >= len(data):
                    break
                part = data[i:i + n]
                self.wfile.write(b"%X;ext=1\r\n" % len(part) + part + b"\r\n")
                i += n
            self.wfile.write(b"0\r\nX-Trailer: yes\r\n\r\n")
        else:
            self.wfile.write(data)

    def any(self):
        if self.die:                                   # /once: the next request finds a dead connection
            self.close_connection = True
            return
        u = urllib.parse.urlsplit(self.path)
        q = dict(urllib.parse.parse_qsl(u.query))
        n = int(q.get("n", 1000))
        p = u.path
        with self.server.lock:
            self.server.log.append(f"{self.command} {self.path}")
        data = self.body() if p != "/refuse" else b""
        if p == "/echo":
            self.send(json.dumps({"method": self.command, "path": self.path, "len": len(data),
                                  "sha": hashlib.sha256(data).hexdigest()[:16], "conn": self.conn_id,
                                  "headers": {k.lower(): v for k, v in self.headers.items()}}).encode(),
                      headers=[("Content-Type", "application/json")])
        elif p == "/len":
            self.send(pattern(n), headers=[("Content-Type", "text/plain")])
        elif p == "/chunked":
            self.send(pattern(n), chunked=True)
        elif p == "/eof":
            self.send(pattern(n), length=False, close=True)
        elif p == "/close":
            self.send(pattern(n), close=True)
        elif p in ("/gzip", "/deflate", "/rawdeflate", "/zmember"):
            d = pattern(n)
            if p == "/gzip":
                z = gzip.compress(d)
            elif p == "/zmember":
                z = gzip.compress(d[:n // 2]) + gzip.compress(d[n // 2:])
            elif p == "/deflate":
                z = zlib.compress(d)
            else:
                z = zlib.compress(d, wbits=-15)
            if q.get("cut"):
                z = z[:-int(q["cut"])]
            if q.get("bad"):
                z = z[:-6] + bytes([z[-6] ^ 1]) + z[-5:]
            asked = "gzip" in self.headers.get("Accept-Encoding", "")
            enc = "deflate" if "deflate" in p else "gzip"
            if asked or q.get("force"):
                self.send(z, headers=[("Content-Encoding", enc)], chunked=bool(q.get("chunked")))
            else:
                self.send(d)
        elif p == "/emptygzip":
            self.send(b"", headers=[("Content-Encoding", "gzip")])
        elif p == "/br":
            self.send(b"xxxx", headers=[("Content-Encoding", "br")])
        elif p == "/bomb":
            c = zlib.compressobj(9, wbits=31)
            z = b"".join(c.compress(bytes(1 << 20)) for _ in range(n)) + c.flush()
            self.send(z, headers=[("Content-Encoding", "gzip")])
        elif p == "/redirect":
            self.send(b"moved", int(q.get("code", 302)), headers=[("Location", q["to"] + "x" * int(q.get("pad", 0)))])
        elif p == "/loop":
            self.send(b"", 302, headers=[("Location", "/loop")])
        elif p == "/status":
            self.send(b"the error page", int(q["code"]))
        elif p == "/once":
            self.send(b"first")
            self.die = True
        elif p == "/drop":                             # keep-alive promised, then closed
            self.send(b"first")
            self.close_connection = True
        elif p == "/interim":
            self.wfile.write(b"HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 103 Early Hints\r\nLink: </x>\r\n\r\n")
            self.send(b"final")
        elif p == "/slow":
            time.sleep(float(q.get("s", 1)))
            self.send(b"late")
        elif p == "/refuse":
            self.send(b"too large", 413, close=True)
        elif p == "/raw":
            self.wfile.write(q["b"].encode("latin-1"))
            self.close_connection = True
        else:
            self.send(b"not found", 404)

    do_GET = do_HEAD = do_POST = do_PUT = do_DELETE = do_PATCH = do_OPTIONS = do_QUERY = any


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, tls=None, family=socket.AF_INET):
        self.address_family = family
        super().__init__(("::1" if family == socket.AF_INET6 else "127.0.0.1", 0), Handler)
        self.lock, self.conns, self.log, self.tls = threading.Lock(), 0, [], tls
        self.port = self.server_address[1]
        threading.Thread(target=self.serve_forever, daemon=True).start()

    def finish_request(self, request, client_address):
        if self.tls:                                   # the handshake in the connection's own thread
            request.settimeout(20)
            try:
                request = self.tls.wrap_socket(request, server_side=True)
            except (OSError, ssl.SSLError):
                return
            try:
                super().finish_request(request, client_address)
                request.unwrap()
            except (OSError, ssl.SSLError, ValueError):
                pass
            finally:
                request.close()
            return
        super().finish_request(request, client_address)

    def handle_error(self, request, client_address):
        pass


def tls_context(cert, key, lo=None, hi=None, curve=None, ask_client=False):
    c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    c.load_cert_chain(cert, key)
    if lo:
        c.minimum_version = lo
    if hi:
        c.maximum_version = hi
    if curve:
        c.set_ecdh_curve(curve)
    if ask_client:
        c.verify_mode = ssl.CERT_OPTIONAL
        c.load_verify_locations(cert)
    return c
