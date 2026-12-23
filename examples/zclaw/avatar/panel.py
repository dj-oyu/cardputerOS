"""Loopback display and message bridge for the QEMU demo."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import json


def serve(emu, token, send, pixels):
    root=Path("build/voice").resolve()
    host="127.0.0.1:18118"

    class Handler(BaseHTTPRequestHandler):
        def log_message(self,*args):
            pass

        def reply(self,body,mime):
            self.send_response(200)
            self.send_header("Content-Type",mime)
            self.send_header("Content-Length",str(len(body)))
            self.send_header("Cache-Control","no-store")
            self.send_header("Cross-Origin-Resource-Policy","same-origin")
            self.send_header("X-Frame-Options","DENY")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            if self.headers.get("Host")!=host:
                return self.send_error(403)
            if self.path=="/":
                return self.reply(Path(__file__).with_name("panel.html").read_bytes(),"text/html; charset=utf-8")
            if self.path=="/speech.mjs":
                return self.reply(Path(__file__).with_name("speech.mjs").read_bytes(),"text/javascript")
            if self.path=="/screen":
                return self.reply(pixels(emu),"application/octet-stream")
            if self.path.startswith("/voice/"):
                p=(root/self.path[7:]).resolve()
                if p.is_relative_to(root) and p.is_file() and p.suffix in (".js",".mjs",".gguf",".wasm",".tsv"):
                    mime={".js":"text/javascript",".mjs":"text/javascript",".wasm":"application/wasm"}
                    return self.reply(p.read_bytes(),mime.get(p.suffix,"application/octet-stream"))
            self.send_error(404)

        def do_POST(self):
            if (self.path!="/chat" or self.headers.get("Host")!=host or
                    self.headers.get("Origin")!="http://"+host or self.headers.get("X-Panel")!="1"):
                return self.send_error(403)
            try:
                n=int(self.headers.get("Content-Length",0))
                if not 0<n<=4096:
                    return self.send_error(413)
                result=send(token,json.loads(self.rfile.read(n)))
            except (ValueError,OSError):
                return self.send_error(502)
            self.reply(json.dumps(result).encode(),"application/json")

    with ThreadingHTTPServer(("127.0.0.1",18118),Handler) as server:
        print("http://"+host+"/",flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
