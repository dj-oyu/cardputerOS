"""The Web app (lib/web): kernels built with tools/build.py --web only."""
import functools
import gzip
import http.server
import json
import os
import re
import subprocess
import threading
import time
import urllib.parse
from concurrent.futures import ThreadPoolExecutor

from czlib import test, check, read_png, Skip
from test_net import _net_session, _wait_ip

SITE = os.path.join(os.path.dirname(__file__), "..", "host", "web", "site")
PAGE = r"web: page: (\d+) px high, (\d+) link pieces, at (-?\d+), (\d+) us, renderer (\d+) KB, heap (\d+) KB, (\d+) us at a stretch"


class _Site(http.server.SimpleHTTPRequestHandler):
    """tests/host/web/site and some answers no file gives."""
    def log_message(self, *a):
        pass

    def reply(self, body, status=200, ctype="text/html", **headers):
        self.send_response(status)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        for k, v in headers.items():
            self.send_header(k.replace("_", "-"), v)
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        self.server.seen.append(self.path)
        p = self.path
        if p == "/loop.html":
            self.reply(b"", 302, Location="/loop.html")
        elif p == "/moved":
            self.reply(b"", 301, Location="/deep/er/page")
        elif p == "/deep/er/page":
            self.reply(b"<title>Moved</title><link rel=stylesheet href=../a.css>moved<style>@import 'x.css';</style>")
        elif p == "/oops":
            self.reply(b"<title>Oops</title><h1>Not here</h1>", 404)
        elif p == "/zip":
            self.reply(gzip.compress(b"<title>Zipped</title>" + b"<p>gzip</p>" * 50), Content_Encoding="gzip")
        elif p == "/sjis":
            self.reply("<title>日本語</title><p>シフトJIS のページ</p>".encode("cp932"), ctype="text/html; charset=Shift_JIS")
        elif p == "/bin":
            self.reply(b"\0" * 100, ctype="application/zip")
        elif p == "/huge":
            self.reply(b"x" * (3 << 20))
        elif p == "/text":
            self.reply(b"a <b> & c\n" * 40, ctype="text/plain")
        elif p == "/slow":
            time.sleep(6)
            self.reply(b"late")
        elif p == "/nest":
            self.reply(b"<title>Nest</title>" + b"<div>" * 30000 + b"deep")
        elif p == "/inline":
            self.reply(b"<title>Inline</title><p>" + b"<b><i>" * 5000 + b"deep")
        elif p == "/long":
            row = b"<tr><td>%d</td><td>some words in a cell</td><td><a href=/oops>link</a></td></tr>"
            self.reply(b"<title>Long</title><table>" + b"".join(row % i for i in range(3000)) + b"</table>")
        elif p == "/words":
            self.reply(b"<title>Words</title>" + b"<p>The quick brown fox jumps over the lazy dog, again and again and again.</p>" * 9000)
        elif p == "/steal":
            self.reply(b"<title>Steal</title><a href='file:///sd/web/note.txt'>card</a><img src='file:///sd/web/x.png'>")
        elif p == "/spin":
            self.reply(b"<title>Spin</title><p id=p>before</p><button onclick=\"document.title = 'Pressed'\">b</button>"
                       b"<script>p = document.querySelector('p'); p.textContent = 'working'</script><script>for (;;);</script>")
        elif p == "/wipe":
            self.reply(b"<title>Wipe</title><p>words</p><a href=/oops>link</a><script>setTimeout(() => {"
                       b"document.body.replaceChildren(document.createElement('div')); null.x }, 50)</script>")
        elif p == "/eat":
            self.reply(b"<title>Eat</title><p>x</p><script>const a = []; for (;;) a.push(new Array(1000).fill(a.length))</script>")
        elif p == "/deep":
            self.reply(b"<title>Deep</title><p>x</p><script>try { (function f() { f() })() } catch (e) { console.log('caught', e.name) }"
                       b"try { (function f() { [1].map(f) })() } catch (e) { console.log('nested', e.name) }"
                       # the parser begins at every depth of the nested calls
                       b"const src = '('.repeat(20000) + 1 + ')'.repeat(20000); let refused = 0; function g() { try { (0, eval)(src) } catch { refused++ } [1].map(g) }"
                       b"try { g() } catch (e) { console.log('both', e.name, refused > 0) }"
                       b"try { eval('('.repeat(100000)) } catch (e) { console.log('parsed', e.name) }</script>")
        elif p == "/nodes":
            self.reply(b"<title>Nodes</title><p>x</p><script>try { for (;;) document.body.append(document.createElement('p')) }"
                       b"catch (e) { console.log('stopped', e.name) }</script>")
        elif p == "/errors":
            self.reply(b"<title>Errors</title><script>syntax error here</script><script>null.x</script>"
                       b"<script>Promise.reject(new Error('lost'))</script><script src=/none.js></script>"
                       b"<script type=module>import 'x'</script><script>console.log('still here')</script>")
        elif p == "/moved.js":
            self.reply(b"", 302, Location="/js/mod/moved/x.js")
        elif p == "/js/mod/moved/x.js":
            self.reply(b"import '../inner/far.js'; export default new URL('../inner/far.js', import.meta.url).pathname", ctype="text/javascript")
        elif p == "/away.js":
            self.reply(b"", 302, Location=self.server.elsewhere + "/js/mod/lib.js")
        elif p == "/echo":
            h = {k: self.headers.get(n) for k, n in (("mine", "X-Mine"), ("cookie", "Cookie"), ("origin", "Origin"), ("referer", "Referer"))}
            self.reply(json.dumps(h).encode(), ctype="application/json")
        elif p.startswith("/keep"):                 # web.state: sets cookies and storage with ?set, and says what is there
            sent = sorted(c.split("=")[0] for c in (self.headers.get("Cookie") or "").split("; ") if c)
            lines = {"Set_Cookie": "k_long=SECRET1; Max-Age=86400; HttpOnly", "set_cookie": "k_short=SECRET2"} if "?set" in p else {}
            script = """const names = document.cookie.split("; ").filter(c => c).map(c => c.split("=")[0]).sort();
                console.log("KEEP", JSON.stringify([SENT, names, localStorage.kept ?? null, sessionStorage.kept ?? null, navigator.cookieEnabled]));
                onpopstate = e => console.log("POP", JSON.stringify([e.state, location.search]));
                if (location.search === "?set") {
                    document.cookie = "k_mine=SECRET3; max-age=86400";
                    localStorage.kept = sessionStorage.kept = "yes";
                    onload = () => { history.replaceState("a", "", "?a"); history.pushState("b", "", "?b"); console.log("SET"); };
                }""".replace("SENT", json.dumps(sent))
            body = f"<!doctype html><title>Keep</title><p>Kept</p><script>{script}</script>".encode()
            self.reply(body, **lines)
        elif p == "/cookie":
            self.reply(b"x", ctype="text/plain", Set_Cookie="id=1", X_Other="seen")
        elif p == "/exposed":
            self.reply(b"x", ctype="text/plain", Access_Control_Allow_Origin="*", Access_Control_Expose_Headers="X-Shown", X_Shown="1", X_Kept="1")
        elif p == "/canvas2":
            body = open(os.path.join(SITE, "canvas.html"), "rb").read()
            self.reply(b"<script>elsewhere = '%s'</script>" % self.server.elsewhere.encode() + body)
        elif p == "/paint":
            # one turn that asks for minutes of drawing
            self.reply(b"<title>Paint</title><p>text</p><canvas id=c width=1500 height=1500></canvas><script>const c = document.getElementById('c')"
                       b".getContext('2d'); c.shadowBlur = 40; c.shadowColor = 'red'; for (let i = 0; i < 1e5; i++) { c.beginPath(); "
                       b"c.arc(700, 700, 600, 0, 7); c.fill(); } console.log('all done')</script>")
        elif p == "/fetch2":
            page = open(os.path.join(SITE, "fetch.html"), "rb").read()
            self.reply(page.replace(b'elsewhere = ""', b'elsewhere = "%s"' % self.server.elsewhere.encode()))
        elif p == "/for-all.json":
            self.reply(b'{"open": true}', ctype="application/json", Access_Control_Allow_Origin="*")
        elif p == "/for-example.js":
            self.reply(b"export default 1", ctype="text/javascript", Access_Control_Allow_Origin="https://example.com")
        elif p == "/for-you.js":
            who = self.headers.get("Origin", "")
            self.reply(b"export default '%s'" % who.encode(), ctype="text/javascript", Access_Control_Allow_Origin=who)
        elif p == "/modules2":
            page = open(os.path.join(SITE, "modules.html"), "rb").read()
            self.reply(page.replace(b"<script>globalThis.order", b"<script>globalThis.elsewhere = '%s'; globalThis.order" % self.server.elsewhere.encode()))
        elif p.startswith("/chain/"):          # each module imports the next one
            n = int(p[7:])
            self.reply((f"import '/chain/{n - 1}'" if n else "globalThis.end = 1").encode(), ctype="text/javascript")
        elif p.startswith("/long-chain/"):
            self.reply(b"<title>Chain</title><p>x</p><script>onerror = e => console.log('chain error', e)</script>"
                       b"<script type=module onerror=\"console.log('chain broken')\" src=/chain/" + p[12:].encode() + b"></script>"
                       b"<script type=module>console.log('chain end', globalThis.end)</script>")
        elif p == "/endless":
            self.reply(b"<title>Endless</title><p>x</p><script type=module>import './js/mod/lib.js'; console.log('spinning'); for (;;);</script>")
        elif p == "/big.js":
            self.reply(b"".join((b"" if i % 100 else b"export ") + b"function f%d(a, b) { const c = a * %d + b; return c > 3 ? { c, name: 'f%d' } : [a, b].map(x => x + 1); }\n"
                                % (i, i, i) for i in range(17000)) + b"console.log('big ran')", ctype="text/javascript")
        elif p.startswith("/pad/"):                 # a script of so many KB
            n = int(p[5:].split(".")[0])
            self.reply(b"console.log('pad ran');".ljust(n << 10, b" "), ctype="text/javascript")
        elif p == "/pads":
            self.reply(b"<title>Pads</title><p>x</p><script src=/pad/6000.js></script><script src=/pad/6200.js></script><script>console.log('pads end')</script>")
        elif p == "/big":
            self.reply(b"<title>Big</title><p>x</p><script>t = performance.now()</script><script type=module>import * as b from '/big.js';"
                       b"console.log('big took', Math.round(performance.now() - t), 'ms', Object.keys(b).length)</script>")
        elif p == "/slowmod":
            self.reply(b"<title>Slow module</title><p>x</p><script>console.log('waiting')</script><script type=module src=/slow></script>")
        elif p.startswith("/near"):
            self.reply(b"<!doctype html><title>Near</title><style>.a { width: 60px; height: 40px; background: url(/square.png?style) }"
                       b".n { display: none; background: url(/square.png?hidden) }</style><p>first <img src='/square.png?first'> <img src='/lost.png'></p>"
                       b"<div class=a></div><div class=n></div><p style='height: 1500px'></p><p>far <img src='/square.png?far'></p><p style='height: 900px'></p>")
        elif p == "/faces":
            self.reply(b"<!doctype html><title>Faces</title><style>@font-face { font-family: F; src: url(/none.ttf) } p { font-family: F }</style>"
                       b"<p>Text in a font of its own</p><a href=/second.html>Next</a>")
        elif p == "/floats":
            self.reply(b"<!doctype html><title>Floats</title><body style='margin: 8px; background: #fff'><p>Text</p><div style='height: 900px'>x</div><p>End</p>"
                       b"<div style='position: fixed; bottom: 0; left: 0; right: 0; background: #fc0'><a href=/second.html>Bar</a> with much to say about cookies</div>"
                       b"<div style='position: fixed; inset: 0; background: #000c; color: #fff'>Dialog</div>"
                       b"<script>addEventListener('click', () => { document.body.append('more'); console.log('BAR', document.querySelector('a').getBoundingClientRect().top > 900); })</script>")
        elif p == "/window":                        # as wide as the window: three columns or one; says what changes
            self.reply(b"""<!doctype html><title>Window</title><style>body { margin: 0; background: #fff } main { display: grid; grid-template-columns: repeat(3, 1fr) }
                section { height: 100px; border: 1px solid #000 } @media (max-width: 600px) { main { display: block } }</style><main></main>
                <script>const wide = matchMedia("(min-width: 600px)"), say = w => console.log("SIZE", w, innerWidth, innerHeight, visualViewport.width, screen.width, wide.matches);
                for (let i = 0; i < 60; i++) document.querySelector("main").insertAdjacentHTML("beforeend", `<section>Section ${i} <a href="#${i}">link ${i}</a></section>`);
                say("load"); addEventListener("resize", () => say("resize")); wide.onchange = e => console.log("MEDIA", e.matches);
                addEventListener("click", e => console.log("PRESS", e.target.textContent, e.clientX, e.clientY));</script>""")
        elif p == "/layer":                         # WebGL that draws the same again and again, below other things; keys: n more text, t turned, p stands still or goes on
            self.reply(b"""<!doctype html><title>Layer</title><style>body { margin: 0; background: #fff; height: 3000px } canvas { position: absolute; left: 100px; top: 40px; width: 600px; height: 300px }
                #a { position: absolute; left: 150px; top: 80px; width: 100px; height: 60px; background: #ff0 } #b { position: absolute; left: 400px; top: 80px; width: 100px; height: 60px; background: rgba(0, 0, 255, .5) }
                #c { position: absolute; left: 50px; top: 250px; font: 30px/40px sans-serif; color: #fff }</style><canvas width=200 height=100></canvas><div id=a></div><div id=b></div><div id=c>Text above the canvas</div>
                <script>const c = document.querySelector("canvas"), gl = c.getContext("webgl", { alpha: false }); let n = 0, said = 0, still = false;
                function draw() { gl.disable(gl.SCISSOR_TEST); gl.clearColor(1, 0, 0, 1); gl.clear(gl.COLOR_BUFFER_BIT); gl.enable(gl.SCISSOR_TEST); gl.scissor(0, 0, 100, 100);
                    gl.clearColor(0, 1, 0, 1); gl.clear(gl.COLOR_BUFFER_BIT); if (++n % 20 == 0 && Date.now() > said + 2000) { said = Date.now(); console.log("FRAMES", n); } if (!still) requestAnimationFrame(draw); }
                addEventListener("keydown", e => { if (e.key == "n") document.querySelector("#a").textContent = "News"; if (e.key == "t") c.style.transform = "rotate(10deg)";
                    if (e.key == "p") { still = !still; console.log("STILL", still); if (!still) draw(); } }); draw();</script>""")
        elif p.startswith("/wide"):                 # with ?js: scripts, which say what they see
            script = ("""<script>const say = w => { const r = document.querySelector("#far").getBoundingClientRect();
                console.log("WIDE", w, scrollX, Math.round(r.left), document.elementFromPoint(r.left + 5, r.top + 5)?.id, document.documentElement.scrollLeft); };
                addEventListener("scroll", () => say("scroll"));
                addEventListener("keydown", e => { if (e.key === "q") scrollTo(0, 0); if (e.key === "w") document.querySelector("input").focus(); });
                addEventListener("click", e => { e.preventDefault(); console.log("AT", e.target.id, e.clientX, e.pageX); if (e.target.id === "in") scrollTo(200, 0); });
                </script>""" if "?js" in p else "")
            self.reply(("<!doctype html><title>Wide</title><body style='margin: 0; font: 16px/20px monospace'><p style='margin: 0'>Some text and <a href=/oops id=first>first</a></p>"
                        "<pre id=box style='overflow-x: auto; width: 300px; background: #eef; margin: 0'>A line of code that is much wider than its box and goes on to <a id=in href=/second.html>in</a>\n</pre>"
                        "<table border=1 style='width: 700px'><tr><td>Model<td>A cell<td>Another cell<td><a id=far href=/text>far</a></table>"
                        f"<form action=/oops style='margin-left: 600px'><input name=q style='width: 80px'></form><div style='height: 500px'></div>{script}").encode())
        elif p in ("/frames", "/frames?js"):         # with ?js: scripts, one of which adds the frame
            subject = urllib.parse.quote(f"http://{self.headers['Host']}/index.html", safe="")
            frame = ("<iframe src='/second.html' width=280 height=90 frameborder=0></iframe>"
                     f"<iframe src='/card' width=280 height=90 frameborder=0 data-content='{subject}'></iframe>")
            if "js" in self.path:
                frame = f"""<script>for (const t of ["click", "mousedown"]) document.addEventListener(t, e => {{ console.log("HEARD", t); e.preventDefault(); }});
                    document.body.insertAdjacentHTML("beforeend", "<div onclick=0>{frame}</div>"); console.log("READY")</script>"""
            self.reply(f"<!doctype html><title>Frames</title><body><p>Before</p>{frame}".encode())
        elif p == "/save":
            self.reply("<title>Save: a/b 日本</title><style>.no { display: none }</style><nav><a href=/home>Home</a> <a href=/a>Menu</a></nav><main><h1>Title</h1>"
                       "<p>A <b>paragraph</b> with a <a href=second.html>link</a>, and enough prose to be what the page is about, for whoever looks for it.</p>"
                       "<p>Another one of the same kind, which is also long enough to count, with commas, and a full stop at its end.</p>"
                       "<p class=no>hidden</p></main><div style='height: 1300px; background: #20a060'></div>"
                       "<p><img src='/square.png?end' width=60 height=60 style='display: block'></p>".encode(), ctype="text/html; charset=utf-8")
        elif p == "/built":                         # web.read: nothing but what scripts make, some of it late
            self.reply(b"<title>Built</title><div id=app></div><script>const say = t => { const p = document.createElement('p'); p.textContent = t; document.getElementById('app').append(p) };"
                       b"fetch('/slow-data').then(r => r.text()).then(t => { say('fetched ' + t + ', and a sentence that is long enough to be read.');"
                       b"setTimeout(() => say('late words, cookies: ' + document.cookie + ' stored: ' + localStorage.kept), 600) });"
                       b"fetch('http://127.0.0.1:22/').catch(e => say('no way to the device itself, says the page.'))</script>")
        elif p == "/slow-data":
            time.sleep(1.5)
            self.reply(b"data", ctype="text/plain")
        elif p == "/inwards":
            self.reply(b"", 302, Location="http://127.0.0.1:22/")
        elif p == "/go":
            self.reply(b"<title>Go</title><script>location.href = '/second.html'</script>")
        elif p == "/grab":
            self.reply(b"<title>Grab</title><script src='file:///sd/web/x.js'></script><script>location.href = 'file:///sd/web/note.txt'</script>")
        else:
            super().do_GET()


def _serve():
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(_Site, directory=SITE))
    srv.seen = []
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv, f"http://10.0.2.2:{srv.server_address[1]}"


class _Browser:
    def __init__(self, ctx, name, **kw):
        ctx.require_symbols("czweb_session", what="the Web app (build.py --web)")
        self.ctx, self.name = ctx, name
        self.srv, self.base = _serve()
        try:
            self.g = _net_session(ctx, name, **kw)
        except BaseException:
            self.srv.shutdown()
            raise

    def __enter__(self):
        check(_wait_ip(self.ctx, self.g), "no DHCP lease")
        return self

    def __exit__(self, *exc):
        self.g.stop()
        self.srv.shutdown()
        self.srv.server_close()

    def do(self, act, expect=PAGE, timeout=15):
        """act(), then the log line it leads to."""
        m0 = self.g.mark()
        act()
        m = self.g.wait(expect, timeout, start=m0)
        check(m, f"no /{expect[:40]}/: {self.g.since(m0)[-500:]!r} {self.g._fault_note()}")
        time.sleep(0.5)
        return m

    def open(self, url, expect=PAGE, timeout=15):
        """From the shell: the app starts again, and its start page comes first."""
        if expect == PAGE:
            expect = rf"{PAGE}[\s\S]*?{PAGE}"
        return self.do(lambda: self.g.serial(f"web {url if '://' in url else self.base + url}\n"), expect, timeout)

    def key(self, name, expect=None):
        if expect:
            return self.do(lambda: self.g.key(name), expect)
        self.g.key(name)
        time.sleep(0.4)

    def shot(self, name):
        self.g.shot(self.ctx.artifact(f"{self.name}-{name}.png"))


@test("near", "web")
def web_near(ctx):
    """Pictures come by themselves when they are nearly in sight, once each, also one that is not there; with web.images=0
    none does."""
    with _Browser(ctx, "web-near") as b:
        def asked():
            time.sleep(2.5)
            got = sorted(p for p in b.srv.seen if ".png" in p)
            b.srv.seen.clear()
            return got
        b.open("/near")
        got = asked()
        check(got == ["/lost.png", "/square.png?first", "/square.png?style"], f"at the top: {got}")
        b.shot("top")
        b.key("DOWN"), b.key("UP")
        got = asked()
        check(got == [], f"again: {got}")
        for _ in range(11):
            b.g.key("SPACE")
        got = asked()
        check(got == ["/square.png?far"], f"further down: {got}")
        b.shot("far")
        b.g.cmd("cfg set web.images 0")
        b.open("/near?")
        got = asked()
        check(got == [], f"web.images=0: {got}")
        b.key("i", PAGE)
        got = asked()
        check("/square.png?far" in got, f"asked for with I: {got}")
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    return "near what is shown, once, and not with web.images=0"


def _from_card(sd, path, out):
    r = subprocess.run(["mcopy", "-n", "-o", "-i", sd + "@@1M", "::" + path, out], capture_output=True, text=True)
    check(r.returncode == 0, f"mcopy {path}: {r.stderr}")
    return out


@test("save", "web")
def web_save(ctx):
    """The page as Markdown and JPEG, by the shell and with S: names after the title, nothing written over, far pictures fetched
    for the whole page, and refusals."""
    sd = ctx.sd_image("web-save")
    with _Browser(ctx, "web-save", sd=sd) as b:
        say = b.g.cmd("web markdown /sd/x.md")
        check("the Web app is not open" in say, f"without the app: {say!r}")
        b.open("/save")
        time.sleep(1)
        check(not any("end" in p for p in b.srv.seen), f"asked for before: {b.srv.seen}")
        say = b.g.cmd("web markdown /sd/whole.md", timeout=30)
        check("/sd/whole.md" in say, f"markdown: {say!r}")
        say = b.g.cmd("web markdown main /sd/main.md", timeout=30)
        check("/sd/main.md" in say, f"main: {say!r}")
        say = b.g.cmd("web jpeg view /sd/view.jpg", timeout=30)
        check("/sd/view.jpg" in say and not any("end" in p for p in b.srv.seen), f"view: {say!r}")
        say = b.g.cmd("web jpeg /sd/whole.jpg", timeout=60)
        check("/sd/whole.jpg" in say and "/square.png?end" in b.srv.seen, f"jpeg: {say!r} {b.srv.seen}")
        say = b.g.cmd("web jpeg /sd/no/such/folder.jpg", timeout=30)
        check(re.search(r"web: \w", say) and "text" not in say, f"a bad folder: {say!r}")
        say = b.g.cmd("web markdown a b c")
        check("usage" in say, f"usage: {say!r}")
        b.key("s")
        b.shot("menu")
        b.key("ENTER", r"web: saved as Markdown: 0")
        b.shot("saved")
        b.key("s")
        b.key("ENTER", r"web: saved as Markdown: 0")
        names = b.g.cmd("ls /sd/web")
        check("Save_ a_b 日本.md" in names and "Save_ a_b 日本 2.md" in names, f"names: {names!r}")
        b.key("s"), b.key("DOWN"), b.key("DOWN")
        b.key("ENTER", r"web: saved as JPEG: 0")
        m = b.open("file:///sd/whole.jpg", rf"{PAGE}[\s\S]*?{PAGE}[\s\S]*?{PAGE}")     # it opens again, as a page with one picture
        check(int(m.group(15)) > 1400, f"the JPEG as a page: {m.group(0)}")
        for _ in range(4):
            b.g.key("SPACE")
        time.sleep(1)
        b.shot("jpeg")                          # green, with a seam at row 512
        b.key("END")
        b.shot("jpeg-end")
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    whole = open(_from_card(sd, "/whole.md", ctx.artifact("web-save-whole.md")), encoding="utf-8").read()
    main = open(_from_card(sd, "/main.md", ctx.artifact("web-save-main.md")), encoding="utf-8").read()
    check("[Home](" in whole and "# Title" in whole and "**paragraph**" in whole and "/second.html)" in whole and "hidden" not in whole, whole)
    check("# Title" in main and "Home" not in main, main)
    def size(name):                            # the pixels: tests/host/web/session_test.c
        d = open(_from_card(sd, f"/{name}.jpg", ctx.artifact(f"web-save-{name}.jpg")), "rb").read()
        at = d.index(b"\xff\xc0")
        check(d[:2] == b"\xff\xd8" and d[-2:] == b"\xff\xd9", f"{name}: no whole JPEG")
        return int.from_bytes(d[at + 7:at + 9], "big"), int.from_bytes(d[at + 5:at + 7], "big")
    view, page = size("view"), size("whole")
    check(view == (320, 147) and page[0] == 320 and page[1] > 1400, f"sizes: {view} {page}")
    return f"Markdown {len(whole)} and {len(main)} characters, JPEG {page[0]}x{page[1]}"


@test("read", "web")
def web_read(ctx):
    """`web read`: the text without a window, with what scripts build, but without the cookies of the app and without a way into
    another private network; and the app goes first."""
    with _Browser(ctx, "web-read") as b:
        def read(path, more="", timeout=40):
            m0 = b.g.mark()
            b.g.serial(f"web read {b.base}{path}{more}\n")
            check(b.g.wait(r"read without a window: ", timeout, start=m0), f"{path}: {b.g.since(m0)!r}")
            b.g.wait_quiet(0.5, 5)
            return b.g.since(m0)
        say = read("/save")
        check("# Title" in say and "with a link, and" in say and "Home" not in say and "hidden" not in say, f"text: {say!r}")
        check("Save: a/b 日本" in say and b.base + "/save" in say, f"title and address: {say!r}")
        say = read("/save", " links")
        check("[link](" in say and "/second.html)" in say, f"links: {say!r}")
        check(not any(".png" in p for p in b.srv.seen), f"pictures: {b.srv.seen}")
        b.open("/keep?set", r"SET")
        time.sleep(1)
        say = b.g.cmd(f"web read {b.base}/save")
        check("The Web app is open" in say, f"with the app: {say!r}")
        b.do(lambda: b.g.key("ESC"), "POP", 5)
        for _ in range(4):
            b.g.key("ESC")
            time.sleep(0.7)
        say = read("/built")
        check("fetched data" in say and "late words, cookies: stored: undefined" in say, f"built by scripts: {say!r}")
        check("no way to the device itself" in say, f"a request inwards: {say!r}")
        say = read("/echo")
        check("k_long" not in say, f"cookies: {say!r}")
        say = read("/go")
        check("/second.html" in say, f"a script goes elsewhere: {say!r}")
        check("private network" in read("/inwards"), "a redirect inwards")
        check("HTTP 404" in read("/oops"), "an error page")
        check("Only http and https" in b.g.cmd("web read file:///sd/system/settings.ini"), "a file of the card")
        check("Only http and https" in b.g.cmd(f"web read http://user@10.0.2.2/"), "a user in the address")
        say = read("/spin", timeout=60)
        check("working" in say, f"an endless script: {say!r}")
        b.g.serial(f"web read {b.base}/slow &\n")
        time.sleep(1.5)
        b.open("/index.html", timeout=20)
        check(re.search(r"read without a window: -\d+", b.g.log), "the app goes first")
        b.shot("after")
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    return "text, links, scripts, no cookies, no way inwards, the app first"


@test("frames", "web")
def web_frames(ctx):
    """An <iframe> is a box with the name of its site: not loaded, reached like a link, also in a
    box higher than the screen that takes clicks, opened by Enter and by a click, with
    scripts and without, and Esc leads back."""
    with _Browser(ctx, "web-frames") as b:
        for query in "", "?js":
            b.srv.seen.clear()
            first = b.open("/frames" + query)
            time.sleep(1.5)                 # the one that the script adds
            check(b.srv.seen == ["/frames" + query], f"asked for {b.srv.seen}")
            b.key("RIGHT")
            b.shot("frame" + query[1:])
            m = b.key("ENTER", PAGE)
            check("/second.html" in b.srv.seen, f"opened: {b.srv.seen}, {m.group(0)}")
            b.shot("opened" + query[1:])
            m0 = b.g.mark()
            b.key("ESC", PAGE)
            time.sleep(1.5)
            b.g.cmd("mouse at 100 90")
            by_click = b.do(lambda: b.g.cmd("mouse click"), PAGE)
            check(by_click.group(1) == m.group(1) != first.group(8), f"by a click: {by_click.group(0)}")
            b.shot("clicked" + query[1:])
            check("HEARD" not in b.g.since(m0), "the page heard of it")
            b.key("ESC", PAGE)              # a card with the address of what it is about
            time.sleep(1.5)
            b.key("END"), b.g.cmd("mouse at 100 110")
            b.shot("card" + query[1:])
            b.do(lambda: b.g.cmd("mouse click"), PAGE)
            check("/index.html" in b.srv.seen and "/card" not in b.srv.seen, f"a card: {b.srv.seen}")
    return "a box, by key and click, with and without scripts"


@test("faces", "web")
def web_faces(ctx):
    """From a page with fonts of its own to another one: the fonts loaded anew must not take the place of what has come."""
    with _Browser(ctx, "web-faces") as b:
        b.open("/faces")
        b.key("RIGHT")
        m = b.key("ENTER", PAGE)
        check("/second.html" in b.srv.seen and int(m.group(1)) > 300, f"not the page: {m.group(0)}")
    return "the next page is that page"


@test("card_font", "web")
def web_card_font(ctx):
    """font.cjk is used for all text, and the kernel's fonts for what it lacks.  Here DejaVu Sans, which every card has: letters, no kanji."""
    _scripts(ctx)
    with _Browser(ctx, "web-card-font", sd=ctx.sd_image("web-card-font", settings=["font.cjk=/sd/system/fonts/DejaVuSans.ttf"])) as b:
        ja = b.open("/ja.html", r"ja: ([\d.]+) ([\d.]+)")
        check(27 < float(ja.group(1)) < 30 and ja.group(2) == "24", f"not the fonts expected: {ja.groups()}")     # kernel's: 21 and 24
        time.sleep(1)
        b.shot("ja")
        b.open("/faces")
        ja = b.open("/ja.html", r"ja: ([\d.]+) ([\d.]+)")
        check(27 < float(ja.group(1)) < 30, f"gone after a page with fonts of its own: {ja.groups()}")
        b.g.cmd("cfg set web.card_font 0")
        b.g.cmd("app launcher")
        time.sleep(1)
        off = b.open("/ja.html", r"ja: ([\d.]+) ([\d.]+)")
        check(off.groups() == ("21", "24"), f"not turned off: {off.groups()}")
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    return f"{ja.group(1)} px for abc"


@test("floats", "web")
def web_floats(ctx):
    """A bar of the lower edge comes after the end of the page, also after scripts changed it; H hides a dialog and brings it back."""
    with _Browser(ctx, "web-floats") as b:
        m = b.open("/floats")
        check(int(m.group(8)) > 980, f"no room for the bar: {m.group(0)}")
        b.shot("dialog")
        b.key("h", PAGE)
        b.shot("hidden")
        b.key("h", PAGE)
        b.g.cmd("mouse at 100 90")
        b.do(lambda: b.g.cmd("mouse click"), r"BAR true")
        b.key("END")
        b.shot("end")
        b.key("LEFT")
        b.shot("bar")
        b.key("ENTER", PAGE)
        check("/second.html" in b.srv.seen, f"the link in the bar: {b.srv.seen}")
    return "a bar behind the end, a dialog hidden and shown"


@test("hdmi", "web")
def web_hdmi(ctx):
    """With a monitor the page has the maximised window and the LCD only says what it is: the size for scripts and media queries, a press,
    scrolling that paints only what is new, a smaller window, the monitor unplugged and plugged in again (web-hdmi-*.png)."""
    if not ctx.czrun_has("--hdmi"):
        raise Skip("czrun has no --hdmi")
    with _Browser(ctx, "web-hdmi", extra={"hdmi": "1920x1080", "mouse": "tablet"}) as b:
        def pictures(name):
            hdmi, lcd = (ctx.artifact(f"web-hdmi-{name}{x}.png") for x in ("", "-lcd"))
            check(b.g.hshot(hdmi, 1) is not None, "no picture on the monitor")
            b.g.shot(lcd)
            return read_png(hdmi), read_png(lcd)

        def light(png):
            w, h, rows = png
            return sum(rows[y][x * 3] > 200 for y in range(24, h, 4) for x in range(0, w, 4)) * 16 / (w * (h - 24))
        m = b.open("/window", r"SIZE load (\d+) (\d+) (\d+) (\d+) (\w+)")
        w, h = int(m.group(1)), int(m.group(2))
        check(w == 960 and h > 450 and m.group(3) == m.group(4) == "960" and m.group(5) == "true", f"size: {m.group(0)}")
        time.sleep(1.5)
        page, lcd = pictures("top")
        check(light(page) > 0.8 and light(lcd) < 0.2, f"page on the monitor {light(page):.2f}, on the LCD {light(lcd):.2f}")
        b.g.mouse("at 1300 100")                      # the third column; the title bar has 44 pixels
        m = b.do(lambda: b.g.mouse("click"), r"PRESS (.*) (\d+) (\d+)")
        check("Section 2" in m.group(1) and m.group(2) == "650" and m.group(3) == "28", f"press: {m.group(0)}")
        b.key("DOWN"), b.key("DOWN"), b.key("DOWN"), b.key("UP")
        time.sleep(0.5)
        moved, _ = pictures("moved")
        b.key("h", PAGE)                             # nothing floats here: the same page, all of it painted
        whole, _ = pictures("whole")
        check(moved[2] != page[2], "Down did not scroll")
        rows = [y for y in range(44, 1000) if moved[2][y] != whole[2][y]]
        check(not rows, f"scrolled is not as painted at once: rows {rows[:5]}")
        # a window of the usual size, by the title bar
        def dclick():
            b.g.mouse("at 560 12")
            b.g.mouse("dclick")
        m = b.do(dclick, r"SIZE resize (\d+) (\d+) .* false[\s\S]*MEDIA false")
        check(m.group(1) == "320" and m.group(2) == "147", f"small window: {m.group(0)}")
        pictures("small")
        b.g.hdmi_plug(False)
        time.sleep(3)
        lcd = ctx.artifact("web-hdmi-unplugged-lcd.png")
        b.g.shot(lcd)
        check(light(read_png(lcd)) > 0.7, "the page is not on the LCD without a monitor")
        b.do(lambda: b.g.hdmi_plug(True), r"SIZE resize 960 [\s\S]*MEDIA true")
        time.sleep(1)
        page, lcd = pictures("again")
        check(light(page) > 0.8 and light(lcd) < 0.2, "plugged in again")
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    return f"{w}x{h} on the monitor, 320x147 on the LCD"


@test("layer", "web")
def web_layer(ctx):
    """On a monitor the pictures of WebGL do not go through the page (lib/web/layer.c; without planes the desktop puts them together): the same is seen
    as with web.layers=0, also below other elements, after scrolling, under the menu and a changed page; a turned canvas stays in the page (web-layer-*.png)."""
    if not ctx.czrun_has("--hdmi"):
        raise Skip("czrun has no --hdmi")

    starting = threading.Lock()

    def session(name, on):
        with starting:                               # one card is made at a time
            browser = _Browser(ctx, name, extra={"hdmi": "1920x1080"})
        with browser as b:
            b.g.cmd(f"cfg set web.layers {int(on)}")
            def picture(what):
                path = ctx.artifact(f"{name}-{what}.png")
                b.key("p", "STILL true")             # or half a frame may be on it: the emulated monitor has one buffer
                check(b.g.hshot(path, 1) is not None, "no picture on the monitor")
                b.key("p", "STILL false")
                return read_png(path)[2]
            def settle(act):
                m0 = b.g.mark()
                act()
                if on:
                    check(b.g.wait(r"layer: \d+x\d+ for \d+x\d+ of the window, with a cover", 40, start=m0), f"no layer: {b.g.since(m0)[-600:]!r}")
                check(b.g.wait(r"FRAMES \d+", 40, start=b.g.mark()), "no more frames")
                time.sleep(1)
            settle(lambda: b.open("/layer", r"FRAMES \d+", 60))
            out = [picture("start")]
            if on:
                wm = b.g.cmd("wm")
                check(re.search(r"picture over web: 200x100 for 1200x600, by the CPU, \d+ frames", wm), f"the desktop has no picture: {wm!r}")
            settle(lambda: [settle(lambda: b.key("DOWN")) for _ in range(2)] and b.key("DOWN"))
            out.append(picture("scrolled"))
            settle(lambda: b.key("n"))
            out.append(picture("news"))
            b.key("t")
            check(b.g.wait(r"FRAMES \d+", 40, start=b.g.mark()), "no more frames")
            time.sleep(1.5)
            out.append(picture("turned"))
            if on:
                check("picture over" not in b.g.cmd("wm"), "a turned canvas is no layer")
                m0 = b.g.mark()
                b.g.cmd("app quit web")
                check(b.g.wait(r"scripts began \d+ turns while the last was still being drawn", 10, start=m0), "no frame began before the last was drawn (web.ahead)")
            check(not b.g.faulted(), f"fault: {b.g.faulted()}")
        return out
    with ThreadPoolExecutor(2) as pool:
        with_layers, without = pool.map(lambda on: session("web-layer" if on else "web-layer-off", on), (True, False))
    for what, x, y in zip(("start", "scrolled", "news", "turned"), with_layers, without):                   # the seam of the colours is soft in the page only: 400
        far = sum(max(abs(p - q) for p, q in zip(x[j][i * 3:i * 3 + 3], y[j][i * 3:i * 3 + 3])) > 24 for j in range(60, 1000, 3) for i in range(0, 1920, 3))
        check(far < 700, f"{what}: {far} of 200000 points are others than without layers")
    return "the same with and without layers"


@test("sideways", "web")
def web_sideways(ctx):
    """J and L move a box that is wider inside, then the page; a chosen link or field comes into sight; scripts and the mouse agree about what is where."""
    with _Browser(ctx, "web-sideways") as b:
        def same(x, y):
            return read_png(ctx.artifact(f"web-sideways-{x}.png"))[2][48:] == read_png(ctx.artifact(f"web-sideways-{y}.png"))[2][48:]      # without the clock
        b.open("/wide")
        b.shot("start")
        b.key("l")
        b.shot("box")
        for _ in range(12):
            b.key("l")
        b.shot("end")
        b.key("l")
        b.shot("end2")
        check(not same("start", "box") and not same("box", "end") and same("end", "end2"), "L does not move the box and the page to their ends")
        for _ in range(14):
            b.key("j")
        b.shot("back")
        check(same("start", "back"), "J does not lead back")
        b.key("RIGHT"), b.key("RIGHT")
        b.shot("in")
        rows = read_png(ctx.artifact("web-sideways-in.png"))[2]
        check(rows[72][3 * 590:3 * 596] != rows[72][3 * 400:3 * 406], "no frame around the link in the box")
        b.key("RIGHT")
        b.shot("far")
        b.key("LEFT"), b.key("LEFT")
        b.shot("first")
        b.key("RIGHT"), b.key("RIGHT"), b.key("RIGHT")
        b.key("ENTER")
        b.shot("field")
        b.key("ESC"), b.key("LEFT")
        b.key("ENTER", PAGE)
        check("/text" in b.srv.seen, f"the link far to the right: {b.srv.seen}")
        b.key("ESC", PAGE)
        for _ in range(9):
            b.key("l")
        b.shot("before-save")
        say = b.g.cmd("web jpeg view /sd/side.jpg", timeout=30)
        check("/sd/side.jpg" in say, f"view: {say!r}")
        b.open("file:///sd/side.jpg", rf"{PAGE}[\s\S]*?{PAGE}[\s\S]*?{PAGE}")
        b.shot("saved")                          # what was shown, not the left edge of the page
        b.open("/wide?js")
        b.key("RIGHT"), b.key("RIGHT")
        m = b.do(lambda: b.g.key("ENTER"), r"WIDE scroll (\d+) (-?\d+) (\w+) (\d+)")     # its handler scrolls to 200
        check(m.group(1) == m.group(4) == "200" and m.group(3) == "far", f"scrollTo(): {m.group(0)}")
        b.shot("script")
        m = b.do(lambda: b.g.key("l"), r"WIDE scroll (\d+) (-?\d+) (\w+)")
        check(int(m.group(1)) in (200, 280, 380) and m.group(3) == "far", f"the reader moves the page: {m.group(0)}")
        for _ in range(8):
            b.key("l")
        x = b.g.since(0).rsplit("WIDE scroll ", 1)[1].split()
        check(x[0] != "200" and 0 < int(x[1]) < 320, f"the far link is not in sight: {x[:3]}")
        b.do(lambda: b.g.key("q"), r"WIDE scroll 0 ")
        m = b.do(lambda: b.g.key("w"), r"WIDE scroll (\d+) ")
        check(int(m.group(1)) > 280, f"a field that a script focuses: {m.group(0)}")
        b.key("ESC")
        for _ in range(8):
            b.key("l")
        x = b.g.since(0).rsplit("WIDE scroll ", 1)[1].split()
        b.g.cmd(f"mouse at {int(x[1]) + 8} 72")
        m = b.do(lambda: b.g.cmd("mouse click"), r"AT (\w*) (\d+) (\d+)")
        check(m.group(1) == "far" and int(m.group(3)) - int(m.group(2)) == int(x[0]), f"a click on it: {m.group(0)}")
    return "a box, then the page, links, a field, scripts, the mouse"


@test("browse", "web")
def web_browse(ctx):
    """A page with a linked style sheet over HTTP; links by key (also to a fragment and over two lines),
    back to the old place, reload, pictures, an address typed by hand, and leaving with Esc."""
    with _Browser(ctx, "web-browse") as b:
        b.g.cmd("cfg set web.images 0")    # only when asked for
        m = b.open("/index.html")
        check(int(m.group(9)) == 7, f"link pieces: {m.group(0)}")
        check({"/index.html", "/css/site.css", "/css/missing.css"} <= set(b.srv.seen), f"asked for {b.srv.seen}")
        b.shot("page")
        b.key("RIGHT")
        b.shot("link")
        m = b.key("ENTER", PAGE)
        check("/second.html" in b.srv.seen[-2:] and int(m.group(3)) > 300, f"fragment: {m.group(0)}, {b.srv.seen}")
        b.shot("fragment")
        n = len(b.srv.seen)
        b.key("RIGHT"), b.key("RIGHT")
        m = b.key("ENTER", PAGE)
        check(len(b.srv.seen) == n and int(m.group(3)) > 300, f"a fragment of the same page asks the server: {b.srv.seen[n:]}")
        m = b.key("ESC", PAGE)             # the link led to where the page already was: no entry of its own
        check(int(m.group(2)) == 7, f"back: {m.group(0)}")
        tall = b.key("i", PAGE)
        check(int(tall.group(1)) > int(m.group(1)) and "/square.png" in b.srv.seen, f"pictures: {tall.group(0)}")
        b.shot("images")
        b.key("SPACE")
        b.shot("end")
        b.key("r", PAGE)
        b.key("g")
        for _ in range(60):
            b.g.key("BACKSPACE")
        b.g.type(b.base[7:] + "/text")
        time.sleep(0.5)
        b.shot("address")
        b.key("ENTER", PAGE)
        b.shot("text")
        b.key("ESC", PAGE)
        b.key("ESC", PAGE)
        b.key("ESC", r"web: closed, renderer holds \d+ KB")
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    return "links, fragments, back, pictures, typed address"


@test("answers", "web")
def web_answers(ctx):
    """Redirects (and what is relative to their end), 404 pages, gzip, Shift_JIS, files that cannot be
    shown, a redirect loop, a page over 2 MB, no server, and Esc while a server keeps silent."""
    with _Browser(ctx, "web-answers") as b:
        b.open("/moved")
        check("/deep/a.css" in b.srv.seen, f"relative to the old address: {b.srv.seen}")
        b.open("/oops")
        b.shot("404")
        b.open("/zip")
        b.shot("gzip")
        b.open("/sjis")
        b.shot("sjis")
        b.open("/square.png")
        b.shot("picture")
        b.open("/bin", r"web: not loaded: Cannot show application/zip")
        b.shot("bin")
        b.open("/loop.html", r"web: not loaded: .*redirect")
        b.open("/huge", r"web: not loaded: The page is too large", 30)
        b.open("http://10.0.2.2:9/", r"web: not loaded: cannot connect")
        m0 = b.g.mark()
        b.g.serial(f"web {b.base}/slow\n")
        time.sleep(2.5)
        b.shot("loading")
        b.do(lambda: b.g.key("ESC"), r"web: not loaded: Stopped")
        check(not re.search(PAGE + r"[\s\S]*" + PAGE, b.g.since(m0)), "the page came after Esc")
        time.sleep(0.5)
        b.shot("stopped")
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    return "redirect, 404, gzip, Shift_JIS, refusals, Esc"


@test("heavy", "web", slow=True)
def web_heavy(ctx):
    """30000 nested blocks, 10000 nested inline elements, a table of 3000 rows and 700 KB of text: shown or
    given up with a message, never a crash; the app works afterwards and does not keep the memory."""
    times = []
    with _Browser(ctx, "web-heavy") as b:
        for p in ("/nest", "/inline", "/long", "/words"):
            m = b.open(p, rf"{PAGE}[\s\S]*?(web: page: [^\n]*|web: trap [^\n]*)", 60)
            times.append(f"{p[1:]}: {m.group(8)[5:140]}")
            b.shot(p[1:])
        m = b.open("/index.html")
        check(int(m.group(9)) == 7, "the small page after them")
        heap = int(m.group(13))
        b.open("/index.html")
        m = b.open("/index.html")
        check(int(m.group(13)) < heap + 1024, f"heap grows: {heap} -> {m.group(13)} KB")
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    return "; ".join(times)


@test("limit", "web")
def web_limit(ctx):
    """With web.memory_mb = 12 a long page does not fit: the renderer traps, the app says so and shows the
    next page; three rounds of it do not eat the heap."""
    with _Browser(ctx, "web-limit", sd=ctx.sd_image("web-limit", no_music=True, settings=["web.memory_mb=12"])) as b:
        b.open("/index.html")
        heaps = []
        for i in range(6):
            b.g.key("g")
            time.sleep(0.4)
            for _ in range(60):
                b.g.key("BACKSPACE")
            b.g.type(b.base[7:] + ("/words" if i % 2 == 0 else "/index.html"))
            time.sleep(0.4)
            if i % 2 == 0:
                b.key("ENTER", r"web: trap [^\n]*")
                b.shot("trap")
                b.key("ENTER")
            else:
                heaps.append(int(b.key("ENTER", PAGE).group(6)))
        b.shot("after")
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
        check(heaps[-1] < heaps[0] + 3 * 1024, f"traps leak: {heaps} KB")
    return f"heap after traps: {heaps} KB"


@test("card", "web")
def web_card(ctx):
    """Pages from the card (file:///sd/...) with a style sheet beside them; no page of a site gets at the
    card, and /sd/system is closed to all."""
    page = ctx.artifact("web-card.html")
    with open(page, "w") as f:
        f.write("<title>Card</title><link rel=stylesheet href='my%20style.css'><p>From the card</p>"
                "<a href='file:///sd/system/settings.ini'>settings</a>")
    css = ctx.artifact("web-card.css")
    with open(css, "w") as f:
        f.write("body { background: #dfd }")
    sd = ctx.sd_image("web-card", no_music=True, extra=[(page, "web/page.html"), (css, "web/my style.css")])
    with _Browser(ctx, "web-card", sd=sd) as b:
        m0 = b.g.mark()
        b.do(lambda: b.g.serial("web /sd/web/page.html\n"), rf"{PAGE}[\s\S]*?{PAGE}")
        check("left out" not in b.g.since(m0), "the style sheet of the card is missing")
        b.shot("page")
        b.key("RIGHT")
        b.key("ENTER", r"web: not loaded: ")
        b.key("ENTER")
        b.open("/steal")
        n = b.g.mark()
        b.key("RIGHT"), b.key("ENTER")
        b.shot("refused")
        check(not re.search(r"web: page", b.g.since(n)), "a site opened a file of the card")
        b.key("ENTER")
        b.key("i", r"web: a file of the page is left out")
        for a in ("/sd/system/settings.ini", "/sd/web/../system/settings.ini", "/sd//system/settings.ini", "/sd/SYSTEM/settings.ini"):
            b.do(lambda: b.g.serial(f"web {a}\n"), r"web: not loaded: ")
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    return "card pages, and no way from a site to the card"


def _scripts(ctx):
    ctx.require_symbols("oxide_page", what="page scripts (build.py --web --oxide)")


@test("scripts", "web")
def web_scripts(ctx):
    """A page's scripts: load order, a button that changes text, list and class by key, a timer, a link that
    a handler holds back at first, and js/api.js, which checks the document and events from inside."""
    _scripts(ctx)
    with _Browser(ctx, "web-scripts") as b:
        m0 = b.g.mark()
        b.open("/button.html", r"script: timer done", 30)
        log = b.g.since(m0)
        order = [log.find(x) for x in ("script: job runs", "script: ready Button", "script: load complete 2", "script: timer done")]
        check(-1 not in order and order == sorted(order), f"order: {order} {log[-600:]}")
        b.shot("ticks")
        b.key("RIGHT")
        b.shot("chosen")
        b.key("ENTER", r"script: pressed 1 1")
        b.shot("pressed")
        b.key("RIGHT")
        b.key("ENTER", r"script: link held back")
        b.key("LEFT")
        b.key("ENTER", r"script: pressed 2 2")
        b.shot("twice")
        b.key("RIGHT")
        b.key("ENTER", PAGE)
        check("/second.html" in b.srv.seen, f"the link: {b.srv.seen}")
        b.key("ESC", r"script: timer done")
        m = b.open("/api.html", r"checks: (\d+) good, (\d+) bad[\s\S]*?getAttribute: (\d+) us", 30)
        b.shot("api")
        check(m.group(2) == "0", b.g.since(m0)[-1500:])
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    return f"{m.group(1)} checks inside the page, {m.group(3)} us an operation"


@test("fields", "web")
def web_fields(ctx):
    """Named properties past the 255 cache sites of one function (js/fields.js), then the same page filling its memory."""
    _scripts(ctx)
    checks = None
    with _Browser(ctx, "web-fields") as b:
        for kind in ("", "?objects", "?strings", "?shapes", "?ropes", "?buffers"):
            m = b.open("/fields.html" + kind, r"fields: (ok \((\d+) checks\)|FAILED .*)", 40)
            check(m.group(2), f"{kind}: {m.group(0)}")
            checks = checks or m.group(2)
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    return f"{checks} checks inside the page"


@test("fetch", "web")
def web_fetch(ctx):
    """fetch() and XMLHttpRequest (tests/host/web/site/js/fetch.js checks itself): answers, refusals, the rules of CORS, a cookie."""
    _scripts(ctx)
    other, base = _serve()
    try:
        with _Browser(ctx, "web-fetch") as b:
            b.srv.elsewhere = base
            m0 = b.g.mark()
            m = b.open("/fetch2", r"fetch: (\d+) good, (\d+) bad|scripts end|script error", 30)
            time.sleep(0.5)
            b.shot("page")
            check(m.group(1) and m.group(2) == "0", b.g.since(m0)[-1500:])
            check("/for-all.json" in other.seen and "/js/mod/moved/x.js" in b.srv.seen, f"asked for: {b.srv.seen} {other.seen}")
            check(not b.g.faulted(), f"fault: {b.g.faulted()}")
            return f"{m.group(1)} checks inside the page"
    finally:
        other.shutdown()


@test("state", "web")
def web_state(ctx):
    """Cookies and localStorage outlive the app, session cookies and sessionStorage do not; web.cookies = 1 and 0; the
    shell's `web cookies` and `web forget`; Esc goes through the entries of pushState()."""
    _scripts(ctx)
    with _Browser(ctx, "web-state") as b:
        g = b.g

        def keep(url, *want):
            m = b.open(url, r"KEEP (\[[^\r\n]*\])", 30)
            time.sleep(0.5)
            check(json.loads(m.group(1)) == list(want), f"{url}: {m.group(1)}, not {json.dumps(want)}")

        keep("/keep?set", [], ["k_short"], None, None, True)
        n = len(b.srv.seen)
        m = b.do(lambda: g.key("ESC"), r"POP (\[[^\r\n]*\])")
        check(m.group(1) == '["a","?a"]' and len(b.srv.seen) == n, f"Esc after pushState: {m.group(1)} {b.srv.seen[n:]}")
        b.shot("page")
        b.key("ESC", PAGE)
        b.key("ESC", r"web: closed")
        out = g.cmd("web cookies")
        check("10.0.2.2" in out and re.search(r"1 sites with cookies, 1 with storage", out) and "k_" not in out, f"web cookies: {out!r}")
        out = g.cmd("ls /sd/system/web")
        check("cookies" in out and ".new" not in out, f"files: {out!r}")
        b.do(lambda: g.serial("web /sd/system/web/cookies\n"), r"web: not loaded: ")
        keep("/keep", ["k_long", "k_mine"], ["k_mine"], "yes", None, True)

        g.cmd("cfg set web.cookies 1")
        keep("/keep", [], [], None, None, True)
        keep("/keep?set", [], ["k_short"], None, None, True)
        keep("/keep", [], [], None, None, True)
        g.cmd("cfg set web.cookies 0")
        keep("/keep?set", [], [], None, None, False)
        check("k_" not in g.cmd("web cookies"), "web.cookies=0")
        g.cmd("cfg set web.cookies 2")
        keep("/keep", ["k_long", "k_mine"], ["k_mine"], "yes", None, True)      # the card still has them

        out = g.cmd("web forget example.com")
        check("0 cookies and the storage of 0 sites" in out, f"web forget of another site: {out!r}")
        out = g.cmd("web forget 10.0.2.2")
        check("2 cookies and the storage of 1 sites" in out, f"web forget: {out!r}")
        keep("/keep", [], [], None, None, True)
        check("SECRET" not in g.since(0), "a cookie's value is in the log")
        check(not g.faulted(), f"fault: {g.faulted()}")
    return "kept over a restart, forgotten on demand"


@test("canvas", "web")
def web_canvas(ctx):
    """Canvas 2D (tests/host/web/site/js/canvas.js reads back what it draws): shapes, inks, blending, text, pictures, those of another
    site stay unreadable, an animation; a page that asks for minutes of drawing is stopped; Japanese and the kernel's fonts."""
    _scripts(ctx)
    other, base = _serve()
    try:
        with _Browser(ctx, "web-canvas") as b:
            b.srv.elsewhere = base
            m0 = b.g.mark()
            m = b.open("/canvas2", r"canvas: (\d+) good, (\d+) bad|scripts end", 30)
            check(m.group(1) and m.group(2) == "0", b.g.since(m0)[-2500:])
            m2 = b.g.wait(r"canvas: 20 frames, the last one ([\d.]+) ms", 30)
            time.sleep(0.5)
            b.shot("page")
            b.key("PAGEDOWN")
            time.sleep(0.5)
            b.shot("below")
            b.open("/paint", r"scripts end: stopped", 40)
            b.shot("paint")
            ja = b.open("/ja.html", r"ja: ([\d.]+) ([\d.]+)")
            time.sleep(1)
            check(ja.groups() == ("21", "24"), f"the kernel's fonts are not used: {ja.groups()}")    # 7 and 12 px a character
            b.shot("ja")
            b.key("PAGEDOWN")
            time.sleep(0.5)
            b.shot("ja-below")
            check(not b.g.faulted(), f"fault: {b.g.faulted()}")
            return f"{m.group(1)} checks inside the page, a frame of 40 circles {m2.group(1)} ms"
    finally:
        other.shutdown()


@test("webgl", "web")
def web_webgl(ctx):
    """WebGL (tests/host/web/site/js/webgl.js reads back what it draws): state, errors, shaders, depth, blending, textures, targets, a canvas
    larger than the C API's target; a cube turns; leaving the page while it turns gives the contexts back."""
    _scripts(ctx)
    with _Browser(ctx, "web-webgl") as b:
        m0 = b.g.mark()
        m = b.open("/webgl.html", r"webgl: (\d+) good, (\d+) bad|scripts end", 60)
        check(m.group(1) and m.group(2) == "0", b.g.since(m0)[-2500:])
        m2 = b.g.wait(r"cube: 40 frames, ([\d.]+) ms each, ([\d.]+) ms of script, middle (\d+),(\d+),(\d+),255, error 0", 90)
        check(sum(int(m2.group(i)) for i in (3, 4, 5)) > 70, f"no cube: {m2.group(0)}")
        time.sleep(0.5)
        b.shot("cube")
        b.open("/second.html")
        b.g.wait(r"webgl: 152x110 for 150x110, 4\d frames", 20)
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
        return f"{m.group(1)} checks inside the page, a frame of the cube {m2.group(1)} ms"


@test("modules", "web")
def web_modules(ctx):
    """import and export, import maps, import(), top level await, JSON, the order of scripts, and what fails
    (tests/host/web/site/modules.html checks itself); no JSON of another site and no module of the card."""
    _scripts(ctx)
    other, base = _serve()
    try:
        with _Browser(ctx, "web-modules") as b:
            b.srv.elsewhere = base
            m0 = b.g.mark()
            m = b.open("/modules2", r"modules: (\d+) good, (\d+) bad|scripts end", 30)
            check(m.group(1), b.g.since(m0)[-1500:])
            time.sleep(0.5)
            b.shot("page")
            check(m.group(2) == "0", b.g.since(m0)[-1500:])
            check(b.srv.seen.count("/js/mod/none.js") == 1, f"a missing file asked for again: {b.srv.seen}")
            check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    finally:
        other.shutdown()
        other.server_close()
    return f"{m.group(1)} checks inside the page"


@test("modlimits", "web", slow=True)
def web_modlimits(ctx):
    """A graph of modules as deep as allowed (at least 200) and a deeper one, a large module, one that never ends, and leaving
    the page while one loads."""
    _scripts(ctx)
    with _Browser(ctx, "web-modlimits", sd=ctx.sd_image("web-modlimits", no_music=True,
                                                    settings=["web.script_seconds=3", "power.dim_s=0", "power.sleep_s=0"])) as b:
        first = int(b.open("/index.html").group(13))
        b.open("/long-chain/200", r"script: chain end 1", 60)
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
        b.open("/long-chain/2000", r"script: chain error[^\n]*(too many|too deep)[\s\S]*?script: chain end undefined", 60)
        m0 = b.g.mark()
        b.open("/pads", r"script: pads end", 30)       # 6 MB for a script, not more
        log = b.g.since(m0)
        check(log.count("script: pad ran") == 1 and "too large" in log, log[-1500:])
        # an export costs the engine a look at all before it: hundreds are fine, 17000 take 40 s
        # nothing stops the compiler, but the first look at the clock after it does if it took longer than web.script_seconds
        b.g.cmd("cfg set web.script_seconds 30")
        big = b.open("/big", r"script: big took (\d+) ms 170|script error[^\n]*", 60)
        check(big.group(1), big.group(0))
        b.g.cmd("cfg set web.script_seconds 3")
        b.open("/endless", r"script: spinning[\s\S]*?scripts end: stopped", 30)
        b.shot("endless")
        b.open("/slowmod", r"script: waiting", 20)
        b.do(lambda: b.g.serial(f"web {b.base}/slow\n"), r"app web started", 10)
        b.open("/slowmod", r"script: waiting", 20)     # the app was told to end while it loaded
        t = time.time()
        b.key("ESC", PAGE)
        # net/tls looks for a cancel only when data comes, and /slow says nothing for 6 s
        check(time.time() - t < 8, "leaving a page that loads a module takes longer than the server")
        last = int(b.open("/index.html").group(13))
        check(last < first + 2048, f"heap grows: {first} -> {last} KB")
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    return f"a module of 2 MB: {big.group(1)} ms; heap {first} -> {last} KB"


@test("runaway", "web", slow=True)
def web_runaway(ctx):
    """An endless loop, endless memory, endless recursion, endless nodes and broken scripts: stopped or
    reported, the page stays, the app goes on and gives the memory back; no script gets at the card."""
    _scripts(ctx)
    with _Browser(ctx, "web-runaway", sd=ctx.sd_image("web-runaway", no_music=True, settings=["web.script_seconds=3"])) as b:
        first = int(b.open("/index.html").group(13))
        b.open("/spin", rf"scripts end: stopped[\s\S]*?{PAGE}", 30)
        b.shot("spin")
        b.key("DOWN")
        m0 = b.g.mark()
        b.open("/spin", rf"{PAGE}[\s\S]*?{PAGE}")
        t = time.time()
        b.key("ESC", PAGE)
        check(time.time() - t < 3, "leaving a page with a busy script takes long")
        m0 = b.g.mark()
        m = b.open("/wipe", rf"shown without them\s[\s\S]*?{PAGE}")
        check(m.group(2) == "1", "the page is not back")
        b.shot("wipe")
        time.sleep(1)
        check(b.g.since(m0).count("left an empty page") == 1, "it goes on")
        b.open("/eat", r"scripts end: stopped|script error: [^\n]*", 40)
        b.shot("eat")
        m0 = b.g.mark()
        m = b.open("/deep", r"script: caught [^\n]*[\s\S]*?script: parsed [^\n]*", 40)
        for line in ("nested InternalError", "both InternalError true"):
            check(line in m.group(0), f"/deep: {m.group(0)}")
        b.open("/nodes", r"script: stopped [^\n]*|scripts end: stopped", 60)
        time.sleep(3)
        b.shot("nodes")
        m = b.open("/errors", r"script: still here", 30)
        log = b.g.since(m0)
        check(log.count("script error: ") >= 3, f"errors: {log[-900:]}")
        b.open("/go", rf"{PAGE}[\s\S]*?{PAGE}[\s\S]*?{PAGE}")
        check(b.srv.seen[-2] == "/second.html", f"location.href: {b.srv.seen[-4:]}")
        m0 = b.g.mark()
        b.open("/grab", rf"{PAGE}[\s\S]*?a file for the scripts is left out")
        b.shot("grab")
        check("a file for the scripts is left out" in b.g.since(m0), "a script of the card was read")
        b.key("ENTER")
        last = int(b.open("/index.html").group(13))
        check(last < first + 2048, f"heap grows: {first} -> {last} KB")
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    return f"heap {first} -> {last} KB"


@test("webgl2", "web")
def web_webgl2(ctx):
    _scripts(ctx)
    with _Browser(ctx, "web-webgl2") as b:
        m0 = b.g.mark()
        m = b.open("/webgl2.html", r"webgl2: (PASS|FAIL)|scripts end", 60)
        check(m.group(1) == "PASS", b.g.since(m0)[-1800:])
        b.shot("webgl2")
        return "WebGL 2, GLSL ES 300, uint, UBO, feedback, volume, MRT readback"
