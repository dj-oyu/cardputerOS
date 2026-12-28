"""Loading in the Web app: the cache over a restart and between sites, leaving a page while it loads, no work while idle.
The specs of tests/host/web/specs/loading check the rest; their server has the files and the record."""
import os
import re
import shutil
import ssl
import sys
import time
from urllib.parse import urlencode

from czlib import test, check, Skip
from test_ipv6 import _env
from test_net import _net_session, _test_pki, _wait_ip
from test_web import PAGE
from test_web_spec import spec

HOUR, WEEK, TAG = "Cache-Control: max-age=3600", "Cache-Control: max-age=604800", 'ETag: "1"'


def f(key, what="f", **more):
    return f"/loading/{what}?" + urlencode([("key", key)] + [(k, x) for k, v in more.items() for x in (v if isinstance(v, list) else [v])])


class _Loading:
    def __init__(self, ctx, name, cert=None, **kw):
        ctx.require_symbols("czweb_session", "oxide_page", what="the Web app with scripts (build.py --web --oxide)")
        self.ctx, self.name, self.srv = ctx, name, spec.Server()
        with _env(CZEMU_DNS="cross.test=10.0.2.2"):
            self.g = _net_session(ctx, name, **kw)
        if cert:
            tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            tls.load_cert_chain(cert + ".pem", cert + ".key")
            self.srv.socket = tls.wrap_socket(self.srv.socket, server_side=True, do_handshake_on_connect=False)
        self.base = f"{'https' if cert else 'http'}://10.0.2.2:{self.srv.port}"

    def __enter__(self):
        check(_wait_ip(self.ctx, self.g), "no DHCP lease")
        self.srv.hook("loading")
        self.record = sys.modules["spec_loading_record"][1]
        self.record.clear()
        return self

    def __exit__(self, *exc):
        self.g.stop()
        self.srv.close()

    def do(self, act, expect=PAGE, timeout=20):
        at = self.g.mark()
        act()
        m = self.g.wait(expect, timeout, start=at)
        check(m, f"no /{expect[:50]}/: {self.g.since(at)[-600:]!r} {self.g._fault_note()}")
        time.sleep(0.4)
        return m

    def open(self, url, expect=PAGE, timeout=20):
        """The app starts again; its start page comes first."""
        return self.do(lambda: self.g.serial(f"web '{url if '://' in url else self.base + url}'\n"), rf"{PAGE}[\s\S]*?{expect}", timeout)

    def asked(self, *keys):
        """How often for each, and with If-None-Match how often; then the record is empty."""
        out = [(len(self.record.get(k, [])), sum(bool(e["inm"]) for e in self.record.get(k, []))) for k in keys]
        self.record.clear()
        return out

    def key(self, k, expect=PAGE):
        return self.do(lambda: self.g.key(k), expect)


@test("cached", "web")
def web_cached(ctx):
    """The HTTP cache: a second visit asks for nothing, also after the app was closed (/sd/system/web/cache); R asks whether
    all of it still holds; Esc shows the page before without asking; another site has none of it; a damaged file is not
    used; web.cache = 1 and 0; web forget."""
    with _Loading(ctx, "web-cached") as b:
        g = b.g
        css = f("css", type="text/css", body="p{color:#00f}", pad=3000, head=[WEEK, TAG])
        js = f("js", js="x", body="console.log('ran');", pad=3000, head=[WEEK, TAG])
        page = f("page", type="text/html", head=[WEEK, TAG], pad=2000,
                 body=f'<title>Kept</title><link rel=stylesheet href="{css}"><p>text <a href="/loading/{"f?key=next&type=text/html&body=next"}">next</a><script src="{js}"></script>'.replace("&", "&amp;"))
        three, none = ("page", "css", "js"), [(0, 0)] * 3
        done = rf"{PAGE}[\s\S]*?script: ran"
        b.open(page, done)
        check(b.asked(*three) == [(1, 0)] * 3, "the first visit")
        b.key("ESC"), b.key("ESC", r"web: closed")
        files = re.findall(r"([0-9a-f]{8}\.czc)", g.cmd("ls /sd/system/web/cache"))
        check(files == ["00000001.czc"], f"files: {files}")
        b.open(page, done)
        got = b.asked(*three)
        check(got == none, f"after a restart: {got}")
        b.key("r", done)
        got = b.asked(*three)
        check(got == [(1, 1)] * 3, f"R asks whether it holds: {got}")
        b.key("RIGHT", r"(?=)"), b.key("ENTER")
        b.asked()
        b.key("ESC", done)
        got = b.asked(*three)
        check(got == none, f"back: {got}")
        # from another site: that one learns nothing of the first
        b.open(f"http://cross.test:{b.srv.port}" + f("cross", type="text/html", body=f'<p>x<link rel=stylesheet href="{b.base}{css}">'.replace("&", "&amp;")))
        got = b.asked(*three)
        check(got == [(0, 0), (1, 0), (0, 0)], f"another site: {got}")
        b.key("ESC"), b.key("ESC", r"web: closed")
        out = g.cmd("ls /sd/system/web/cache")
        check(len(re.findall(r"\.czc", out)) == 2 and "new" not in out, f"files: {out!r}")
        # the newest is cut off, a stray one is there, and one is longer than it says
        g.cmd("head -n 1 /sd/system/web/cache/00000001.czc > /sd/system/web/cache/00000009.czc")
        g.cmd("cat /sd/system/web/cache/00000002.czc /sd/system/web/cache/00000001.czc > /sd/system/web/cache/00000008.czc")
        g.cmd("cp /sd/system/web/cache/00000001.czc /sd/system/web/cache/new")
        m0 = g.mark()
        b.open(page, done)
        got = b.asked(*three)
        check(got == none and g.since(m0).count("a damaged file of the cache is deleted") == 2, f"damaged files: {got} {g.cmd('ls /sd/system/web/cache')!r}")
        out = g.cmd("ls /sd/system/web/cache")
        check(sorted(re.findall(r"(\w+\.czc|\bnew\b)", out)) == ["00000001.czc", "00000002.czc"], f"files: {out!r}")
        out = g.cmd("web forget example.com")
        check("files kept" not in out, f"another site: {out!r}")
        out = g.cmd("web forget 10.0.2.2")
        check("the pages and files kept of it too" in out, f"web forget: {out!r}")
        check(".czc" not in g.cmd("ls /sd/system/web/cache"), "files after web forget")
        b.open(page, done)
        got = b.asked(*three)
        check(got == [(1, 0)] * 3, f"after web forget: {got}")
        g.cmd("web forget")
        for mode, again in ((1, none), (0, [(1, 0)] * 3)):
            g.cmd(f"cfg set web.cache {mode}")
            b.open(page, done)
            b.key("RIGHT", r"(?=)"), b.key("ENTER"), b.asked(), b.key("ESC", done)
            got = b.asked(*three)
            check(got == again, f"web.cache={mode}: {got}")
            b.key("ESC"), b.key("ESC", r"web: closed")
            check(".czc" not in g.cmd("ls /sd/system/web/cache"), f"web.cache={mode} writes to the card")
        check("key=css" not in g.since(0).replace(page, ""), "an address in the log")
        check(not g.faulted(), f"fault: {g.faulted()}")
    return "restart, R, back, sites, damage, forget"


@test("tls", "web", slow=True)
def web_tls(ctx):
    """A page over HTTPS: its scripts come over three connections at once, whole and in order; a second page uses them again."""
    if not shutil.which("openssl"):
        raise Skip("host has no openssl")
    pki = ctx.artifact("web-tls-pki")
    shutil.rmtree(pki, ignore_errors=True)
    _test_pki(pki)
    sd = ctx.sd_image("web-tls", extra=[(os.path.join(pki, "ca.pem"), "system/certs/test-ca.pem")])
    with _Loading(ctx, "web-tls", cert=os.path.join(pki, "ip"), sd=sd) as b:
        for key in ("one", "two"):
            page = ("<title>TLS</title><p>x<script>for(i=0;i<9;i++){s=document.createElement('script');s.async=false;"
                    f"s.src='/loading/f?key={key}&pad=30000&wait=100&js='+i;document.head.append(s)}}"
                    "onload=()=>console.log('ran',ran.join(''))</script>")
            m = b.open(f(key + "page", type="text/html", body=page), r"script: ran (\d+)", 30)
            check(m.group(m.lastindex) == "012345678", f"order: {m.group(m.lastindex)}")
            seen = b.record[key]
            most = max(sum(o["start"] <= e["start"] < o["end"] for o in seen) for e in seen)
            check(len(seen) == 9 and most == 3, f"{len(seen)} requests, {most} at once")
            check(len({e["conn"] for e in seen}) <= 4, "connections are not used again")
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    return "9 scripts, 3 at once"


@test("leaving", "web", slow=True)
def web_leaving(ctx):
    """Esc and another page while scripts, pictures and fetch() are on their way: at once, connections closed, all memory
    and threads given back; a request of sendBeacon() still arrives; a page at rest wakes nothing."""
    with _Loading(ctx, "web-leaving") as b:
        g = b.g
        slow = "/loading/drip?key=slow"
        page = f("page", type="text/html", body=(
            f"<title>Slow</title><p>x<script>console.log('going'); for (let i = 0; i < 3; i++) {{ fetch('{slow}&i=' + i).catch(() => {{}}); new Image().src = '{slow}&p=' + i; }} fetch('/loading/f?key=mute&wait=20000').catch(() => {{}});"
            f"addEventListener('keydown', () => {{ navigator.sendBeacon('/loading/f?key=beacon&wait=500', 'x'); location.href = '/loading/f?key=next&type=text/html&body=next'; }})</script>"
            f"<script src='{slow}&s=1'></script>"))
        rest = f("rest", type="text/html", body="<title>Rest</title><p>x<script>fetch('/loading/f?key=one').then(() => console.log('at rest'))</script>")
        heap, took = [], []
        for turn in range(6):
            b.open(page, r"script: going")
            time.sleep(0.8)
            t = time.time()
            b.key("ESC" if turn & 1 else "n")
            took.append(time.time() - t - 0.4)
            m = b.open(rest, rf"{PAGE}[\s\S]*?at rest")
            time.sleep(1)
            heap.append(int(re.search(r"heap:\s+\d+\s+(\d+)", g.cmd("free")).group(1)))
        for _ in range(40):
            left = [e for e in b.record["slow"] if e["end"] is None]
            if not left:
                break
            time.sleep(0.1)
        check(not left and all(e["closed"] for e in b.record["slow"]), f"{len(left)} transfers go on")
        check(len(b.record.get("beacon", [])) == 3, f"beacons: {len(b.record.get('beacon', []))}")
        check(max(took) < 3, f"leaving took {took}")
        time.sleep(1)                    # one server says nothing for 20 s
        out = g.cmd("ps")
        check("webload" not in out, f"threads: {out}")
        time.sleep(35)                   # kept connections go after 30 s
        g.cmd("wakeups")
        time.sleep(5)
        idle = g.cmd("wakeups")
        check("threads woken" in idle and not re.search(r"\n\s+(web|http)", idle), f"wakes while idle: {idle}")
        check(heap[-1] < heap[1] + 256, f"heap grows: {heap} KB")
        g.shot(ctx.artifact("web-leaving-rest.png"))
        check(not g.faulted(), f"fault: {g.faulted()}")
    return f"left in {max(took):.1f} s at most; heap {heap}"


class _Scripts:
    """Scripts for web.ahead, as an area of the server.  Each says one line, and the wrong ones cannot be told apart from
    those that the page's own thread compiles."""
    FILL = "function f%d(a,{b,c}=[a,[a]]){return(a,b)=>({a,b:[c,{c}],d:`${a}${/x[/]+/g}`})}\n"

    def __init__(self):
        fill = "".join(self.FILL % i for i in range(1500))
        self.files = {
            "plain.js": fill + "console.log('plain ' + JSON.stringify(f7(1)(2, 3)) + ' ' + f7.toString().length);",
            "wrong.js": fill + "\nlet let = 1;",
            "deep.js": "// " + "x" * 2000 + "\nconsole.log('deep');" + "(" * 30000 + "1" + ")" * 30000,
            "full.js": "var n=0;" + "n++;" * 60000 + "console.log('full ' + n);",       # more than the worker's memory
            "latin.js": b"// " + b"\xe9" * 2000 + b"\nconsole.log('latin \xe9'.length);",
            "short.js": "console.log('short');",
            "a.js": f"import {{b}} from './b.js'; import * as c from './c.js';\n{fill}export const a = 'a' + b + c.c;",
            "b.js": f"import './c.js';\n{fill}export let b = 'b';",
            "c.js": f"import {{a}} from './a.js';\n{fill}export const c = 'c', later = () => a, u = import.meta.url.split('/').pop();",
            "bad.js": fill + "export {nothing};",
        }
        tags = "".join(f"<script src={n}.js></script>" for n in ("plain", "wrong", "deep", "full", "latin", "short"))
        self.files["page.html"] = (
            "<title>Ahead</title><p>x<script>onerror = (m, u, l, c) => { console.log('error ' + m.slice(0, 60) + ' ' + l + ':' + c); return true; }</script>" + tags +
            "<script type=module>import {a} from './a.js'; import {later, u} from './c.js'; console.log('graph ' + a + later() + u);"
            "await import('./bad.js').catch(e => console.log('bad ' + e.name)); console.log('all done');</script>")

    def answer(self, h, path, query, body):
        text = self.files.get(path[1:])
        if text is not None:
            h.reply(text if isinstance(text, bytes) else text.encode(), ctype="text/html" if path.endswith("html") else "text/javascript")
        return text is not None


@test("ahead", "web", slow=True)
def web_ahead(ctx):
    """Scripts that worker cores parse: the same results and errors as without, also when a worker has not the memory or the
    stack; leaving the page meanwhile; nothing is left of it."""
    with _Loading(ctx, "web-ahead", sd=ctx.sd_image("web-ahead", no_music=True, settings=["web.script_seconds=60"])) as b:
        g = b.g
        b.srv.hooks["ahead"] = _Scripts()
        heap, parsed, said = [], 0, []
        for turn in range(3):
            at = g.mark()
            b.do(lambda: g.serial(f"web '{b.base}/ahead/page.html'\n"), r"script: all done", 60)
            said.append([s for s in re.findall(r"script: ([^\r\n]*)", g.since(at))])
            at = g.mark()
            b.open(f("rest", type="text/html", body="<title>Rest</title><p>x"))
            parsed += sum(map(int, re.findall(r"scripts: (\d+) \(\d+ KB\) parsed on other cores", g.since(at))))
            heap.append(int(re.search(r"heap:\s+\d+\s+(\d+)", g.cmd("free")).group(1)))
        want = [r'plain \{"a":2,"b":\[.*', r"error SyntaxError at 1502:5: .*", r"error SyntaxError at 2:\d+: stack overflow.*", r"full 60000", r"7", r"short", r"graph abcabcc\.js", r"bad SyntaxError", r"all done"]
        for lines in said:
            check(len(lines) == len(want) and all(re.fullmatch(w, s) for w, s in zip(want, lines)), f"{lines}")
        check(parsed >= 12, f"{parsed} parsed on other cores")
        for wait in (0.05, 0.2, 0.4):    # leave while they work
            b.do(lambda: g.serial(f"web '{b.base}/ahead/page.html'\n"), r"app web started")
            time.sleep(wait)
            b.key("ESC", r"(?=)")
        b.open(f("rest", type="text/html", body="<title>Rest</title><p>x"))
        time.sleep(2)
        out = g.cmd("ps")
        check("webparse" not in out, f"threads: {out}")
        heap.append(int(re.search(r"heap:\s+\d+\s+(\d+)", g.cmd("free")).group(1)))
        check(max(heap[1:]) < heap[0] + 512, f"heap grows: {heap} KB")
        check(not g.faulted(), f"fault: {g.faulted()}")
    return f"{parsed} parsed on other cores; heap {heap} KB"
