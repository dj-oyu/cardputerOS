"""Files for the specs of loading, and a record of how they were asked for.
  /f?key=K&...     a file.  type=, body= (or js= a name: a script that notes it ran), head=Name: value (any number), status=, wait=ms before
                   the answer, gate=N: nobody is answered before N requests with this key are here at once (504 after 6 s),
                   stamp=1: the body is another one every time.  pad=N: N spaces more.  With an ETag or Last-Modified in head, a request that asks with it gets 304.
  /drip?key=K      some of an answer, then 1 KB every 50 ms for 10 s, or until the other side closes
  /log?key=K       [{n, method, start, end, conn, status, inm, ims, cc, pragma, cookie, closed}], times in ms
  /picture?...     as /f, a PNG of 2x1 pixels"""
import base64
import json
import sys
import threading
import time
from urllib.parse import parse_qs

# The second server (another origin) loads this file again: both have the same record.
LOCK, LOG, HERE, ROUND = sys.modules.setdefault("spec_loading_record", (threading.Condition(), {}, {}, {}))
PNG = base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAIAAAABCAIAAAB7QOjdAAAAD0lEQVR4nGP4z8AAQkAAAAz/Af/ArL6xAAAAAElFTkSuQmCC")


def _now():
    return int(time.monotonic() * 1000)


def _enter(h, key):
    g = h.headers.get
    e = {"method": h.command, "start": _now(), "end": None, "conn": h.client_address[1], "status": 0, "inm": g("If-None-Match"),
         "ims": g("If-Modified-Since"), "cc": g("Cache-Control"), "pragma": g("Pragma"), "cookie": g("Cookie"), "closed": False}
    with LOCK:
        LOG.setdefault(key, []).append(e)
        e["n"] = len(LOG[key])
    return e


def _gate(key, n):
    """Waits until n are here.  False: they did not come."""
    with LOCK:
        mine = ROUND.get(key, 0)
        HERE[key] = HERE.get(key, 0) + 1
        if HERE[key] >= n:
            HERE[key] = 0
            ROUND[key] = mine + 1
            LOCK.notify_all()
            return True
        if LOCK.wait_for(lambda: ROUND.get(key, 0) != mine, 6):
            return True
        HERE[key] -= 1
        return False


def _drip(h, e):
    h.send_response(200)
    h.send_header("Content-Type", "text/plain")
    h.send_header("Content-Length", "1000000")
    h.end_headers()
    h.close_connection = True
    try:
        for _ in range(200):
            h.wfile.write(b"x" * 1024)
            h.wfile.flush()
            time.sleep(0.05)
    except OSError:
        e["closed"] = True
    e["end"] = _now()


def answer(h, path, query, body):
    q = parse_qs(query, keep_blank_values=True)
    one = {k: v[0] for k, v in q.items()}
    if path == "/log":
        with LOCK:
            out = json.dumps(LOG.get(one["key"], []))
        h.reply(out.encode(), ctype="application/json", headers={"Access-Control-Allow-Origin": "*", "Cache-Control": "no-store"})
        return True
    if path not in ("/f", "/picture", "/drip"):
        return False
    e = _enter(h, one.get("key", ""))
    if path == "/drip":
        _drip(h, e)
        return True
    status, ctype = int(one.get("status", 200)), one.get("type", "text/plain")
    text = one.get("body", "").encode()
    if "js" in one:
        ctype, text = "text/javascript", f"(globalThis.ran ??= []).push({json.dumps(one['js'])});{one.get('body', '')}".encode()
    if path == "/picture":
        ctype, text = "image/png", PNG
    if "stamp" in one:
        text = str(e["n"]).encode()
    text += b" " * int(one.get("pad", 0))
    head = [tuple(v.split(": ", 1)) for v in q.get("head", [])] + [("Access-Control-Allow-Origin", "*")]
    if "gate" in one and not _gate(one["key"], int(one["gate"])):
        status, text = 504, b"they did not come together"
    time.sleep(int(one.get("wait", 0)) / 1000)
    names = {k.lower(): v for k, v in head}
    if (e["inm"] and e["inm"] == names.get("etag")) or (e["ims"] and not e["inm"] and e["ims"] == names.get("last-modified")):
        status = 304
    e["end"], e["status"] = _now(), status
    if status == 304:
        h.send_response(304)
        for k, v in head:
            h.send_header(k, v)
        h.end_headers()
    else:
        h.reply(text, status, ctype, head)
    return True
