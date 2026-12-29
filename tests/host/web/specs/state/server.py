"""Answers for the specs of cookies, requests, history and storage.
  /where          {"other": another port (same site), "cross": another site}
  /echo           what came: {"method", "cookie", "origin", "referer", "type", "body", "mine", "auth", "length"}
  /set?line=...   Set-Cookie lines, as many as wanted; then as /echo
  /go?to=URL      a redirect; status=, line= as above
  /cors?...       as /echo, but only shared as the query says: allow= (Access-Control-Allow-Origin; twice: two lines), cred=, methods=,
                  headers=, expose=; to=: a redirect.  key=: what came is kept for /log?key=
  /log?key=K      the requests kept, for everybody
  /form?action=   a page that sends a form there by POST at once
  /page?...       an HTML page that says to its opener's address what it got: see navigate.html"""
import json
from urllib.parse import parse_qs

LOG = {}


def _seen(h, body):
    g = h.headers.get
    return {"method": h.command, "cookie": g("Cookie"), "origin": g("Origin"), "referer": g("Referer"), "type": g("Content-Type"),
            "body": body.decode("latin-1") if len(body) < 2000 else f"{len(body)} bytes", "mine": g("X-Mine"), "auth": g("Authorization"),
            "length": g("Content-Length"), "ask": g("Access-Control-Request-Method"), "names": g("Access-Control-Request-Headers")}


def answer(h, path, query, body):
    q = parse_qs(query, keep_blank_values=True)
    one = {k: v[0] for k, v in q.items()}
    lines = [("Set-Cookie", v) for v in q.get("line", [])]
    host = h.headers.get("Host", "").rsplit(":", 1)[0]
    if path == "/where":
        cross = "localhost" if host == "127.0.0.1" else "cross.test"
        out = {"other": f"http://{host}:{h.server.other}", "cross": f"http://{cross}:{h.server.port}"}
    elif path == "/echo":
        out = _seen(h, body)
    elif path == "/set":
        out = _seen(h, body)
    elif path == "/go":
        h.reply(b"moved", int(one.get("status", 302)), "text/plain", [("Location", one["to"])] + lines)
        return True
    elif path == "/cors":
        out = _seen(h, body)
        if "key" in one:
            LOG.setdefault(one["key"], []).append(out)
        head = [("Access-Control-Allow-Origin", v) for v in q.get("allow", [])]
        for k, name in (("cred", "Allow-Credentials"), ("methods", "Allow-Methods"), ("headers", "Allow-Headers"), ("expose", "Expose-Headers")):
            if k in one:
                head.append(("Access-Control-" + name, one[k]))
        if "to" in one and h.command != "OPTIONS":
            h.reply(b"moved", int(one.get("status", 302)), "text/plain", head + lines + [("Location", one["to"])])
            return True
        h.reply(json.dumps(out).encode(), int(one.get("status", 200)), "application/json", head + lines + [("X-Shown", "1")])
        return True
    elif path == "/log":
        h.reply(json.dumps(LOG.get(one["key"], [])).encode(), ctype="application/json", headers={"Access-Control-Allow-Origin": "*"})
        return True
    elif path == "/form":
        to = one["action"].replace("&", "&amp;").replace('"', "&quot;")
        h.reply(f"""<!doctype html><title>Form</title><form method=post action="{to}"><input name=a value=1></form>
<script>document.forms[0].submit()</script>""".encode())
        return True
    elif path == "/page":
        text = json.dumps(_seen(h, body)).replace("<", "\\u003c")
        h.reply(f"""<!doctype html><meta charset=utf-8><title>Page</title><script>
const seen = {text}, query = new URLSearchParams(location.search);
const say = {{cookie: seen.cookie, referer: seen.referer, referrer: document.referrer, method: seen.method}};
location.href = query.get("back") + "&got=" + encodeURIComponent(JSON.stringify(say));
</script>""".encode(), headers=lines)
        return True
    else:
        return False
    h.reply(json.dumps(out).encode(), ctype="application/json", headers=lines)
    return True
