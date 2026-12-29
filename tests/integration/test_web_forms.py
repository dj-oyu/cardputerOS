"""Forms in the Web app without the page's scripts, and what only the app itself does: its lists and questions, the
input method, the way back to the answer of a form.  What a page sees of its forms: tests/host/web/specs/forms."""
import functools
import time

from czlib import test, check
from test_web import PAGE, SITE, _Browser, _Site, _serve

ASK = """<!doctype html><meta charset=utf-8><title>Ask</title><style>body{margin:4px;font:12px sans-serif}p{margin:4px 0}</style>
<form method=post action=/moved-307><p>Name <input name=n size=12 required autofocus> <label>Tick <input type=checkbox name=c></label></p>
<p><select name=s><optgroup label=A><option value=1>One<option value=2>Two</optgroup><option value=3 disabled>Three<option value=4>Four</select>
<select name=m multiple size=2><option>x<option>y</select></p>
<p><input type=password name=p size=8> <input type=date name=d> <button name=b value=go>Send</button></p></form>"""
MORE = """<!doctype html><meta charset=utf-8><title>More</title><style>body{margin:4px;font:12px sans-serif}p{margin:4px 0}</style>
<form id=f><p><input name=q size=12> <label for=t>Text</label> <input type=reset></p><p><textarea id=t name=t rows=3 cols=16>one</textarea></p></form>
<form method=post action=/got><textarea name=big style="display:none">%s</textarea><button>Big</button></form>
<form action="file:///sd/web/note.txt"><button>Card</button></form>"""


class _Forms(_Site):
    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", 0))).decode()
        self.server.seen.append(self.path)
        if self.path == "/moved-307":
            self.reply(b"", 307, Location="/got")
            return
        self.server.posts.append((body, self.headers.get("Content-Type"), self.headers.get("Origin")))
        self.reply(f"<title>Got {len(self.server.posts)}</title><p>Thanks</p><a href=/second.html>on</a>".encode())

    def do_GET(self):
        path = self.path.split("?")[0]
        if path == "/cross":
            self.reply(b"<title>Cross</title><form method=post action='%s/got'><button>Go</button></form>" % self.server.other.encode())
        elif path in ("/ask", "/more"):
            self.server.seen.append(self.path)
            self.reply((ASK if path == "/ask" else MORE % ("x" * 1100000)).encode())
        else:
            super().do_GET()


def _forms(srv, other=""):
    srv.posts, srv.other = [], other
    srv.RequestHandlerClass = functools.partial(_Forms, directory=SITE)


def _browser(ctx, name):
    b = _Browser(ctx, name, extra={"mouse": "tablet"})
    _forms(b.srv)
    return b


def _type(b, text):
    b.g.type(text)
    time.sleep(0.5)


@test("forms", "web")
def web_forms(ctx):
    """A form is filled by keys and sent with POST: what is missing, the list of a <select>, the warning about a password, and nothing is sent again unasked."""
    with _browser(ctx, "web-forms") as b:
        b.g.cmd("cfg set web.scripts 0")
        b.open("/ask")
        b.key("TAB"), b.key("TAB"), b.key("TAB"), b.key("TAB"), b.key("TAB"), b.key("TAB")
        b.key("ENTER")
        b.shot("missing")
        check(not b.srv.posts and "/moved-307" not in b.srv.seen, "an incomplete form was sent")
        _type(b, "Jo & fxczg")                       # the letters that are arrows elsewhere
        b.shot("typed")
        b.key("TAB"), b.key("SPACE"), b.key("TAB")
        b.key("ENTER")
        b.shot("list")
        b.key("DOWN"), b.key("ENTER")
        b.key("DOWN")                                # past the disabled one
        b.key("TAB"), b.key("ENTER"), b.key("ENTER"), b.key("DOWN"), b.key("ENTER")
        b.shot("several")
        b.key("ESC"), b.key("TAB")
        _type(b, "pw1")
        b.key("TAB"), b.key("ENTER")
        _type(b, "2024-02-29")
        b.key("ENTER")
        b.shot("filled")
        b.key("TAB"), b.key("ENTER")
        b.shot("warning")
        b.key("ENTER")
        check(not b.srv.posts and "/moved-307" not in b.srv.seen, "sent without a yes")
        b.key("ENTER"), b.key("y", PAGE)
        want = ("n=Jo+%26+fxczg&c=on&s=4&m=x&m=y&p=pw1&d=2024-02-29&b=go", "application/x-www-form-urlencoded", b.base)
        check(b.srv.posts == [want], f"sent: {b.srv.posts}, not {want}")
        b.shot("answer")
        b.key("r"), b.shot("again"), b.key("ENTER")
        check(len(b.srv.posts) == 1, "reload sent it again")
        b.key("r"), b.key("y", PAGE)
        check(b.srv.posts == [want] * 2, f"again: {b.srv.posts}")
        b.key("RIGHT"), b.key("ENTER", PAGE)
        b.key("ESC"), b.key("y", PAGE)
        check(b.srv.posts == [want] * 3, f"back: {b.srv.posts}")
        b.key("RIGHT"), b.key("ENTER", PAGE)
        b.key("ESC"), b.key("ENTER", PAGE)           # no: to the page before it
        b.shot("before")
        check(len(b.srv.posts) == 3 and b.srv.seen[-1] == "/got", f"no: {b.srv.seen[-3:]}")     # that page is in the cache
        b.key("ESC"), b.key("r", PAGE)               # out of the field first
        check(b.srv.seen[-1] == "/ask", f"not the page with the form: {b.srv.seen[-3:]}")
        far, far_base = _serve()                     # the form of another site stays that when it is sent again
        try:
            _forms(far, b.base)
            b.open(far_base + "/cross")
            b.key("RIGHT"), b.key("ENTER", PAGE), b.key("r"), b.key("y", PAGE)
            check([p[2] for p in b.srv.posts[3:]] == [far_base] * 2, f"origins: {b.srv.posts[3:]}, not {far_base}")
        finally:
            far.shutdown()
            far.server_close()
        b.g.cmd("cfg set web.scripts 1")
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    return "typed, chosen, warned, sent, asked before it was sent again"


@test("forms_more", "web")
def web_forms_more(ctx):
    """Without scripts and with them: the mouse on fields and labels, Japanese, Esc in a field, a form that is too large, and one for a file of the card."""
    with _browser(ctx, "web-forms-more") as b:
        for scripts in (0, 1):
            b.g.cmd(f"cfg set web.scripts {scripts}")
            b.open("/more")
            b.g.mouse("at 40 26"), b.g.mouse("click")
            time.sleep(0.5)
            b.g.key("j", "ctrl")
            _type(b, "aiueo")
            b.shot(f"kana{scripts}")
            b.g.key("j", "ctrl")
            time.sleep(0.3)
            _type(b, "g")
            b.shot(f"g{scripts}")
            n = len(b.srv.seen)
            b.key("ESC"), b.key("ESC")               # leaves the field; then there is no page before this one
            check(len(b.srv.seen) == n, "Esc in a field left the page")
            b.open("/more")
            b.g.mouse("at 40 26"), b.g.mouse("click")
            time.sleep(0.5)
            _type(b, "a b")
            b.g.mouse("at 119 26"), b.g.mouse("click")
            time.sleep(0.5)
            b.g.key("END"), b.g.key("ENTER")
            _type(b, "two")
            b.shot(f"label{scripts}")
            b.g.key("TAB", "shift"), time.sleep(0.4), b.g.key("TAB", "shift"), time.sleep(0.4)
            b.key("ENTER", PAGE)
            check(b.srv.seen[-1] == "/more?q=a+b&t=one%0D%0Atwo", f"sent: {b.srv.seen[-1]}")
            for i in range(4):
                b.key("TAB")
            b.key("ENTER")
            b.shot(f"large{scripts}")
            b.key("ENTER")
            check(not b.srv.posts, "a form over the limit was sent")
            m0 = b.g.mark()
            b.key("TAB"), b.key("ENTER")
            b.shot(f"card{scripts}")
            b.key("ENTER")
            check("web: page: " not in b.g.since(m0), "a form opened a file of the card")
        check(not b.g.faulted(), f"fault: {b.g.faulted()}")
    return "mouse, labels, kana, limits with and without scripts"
