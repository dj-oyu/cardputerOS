"""What the pages of forms/ send comes back in the next page, as `sent`; /to/CODE/... leads there first."""
import json


def answer(h, path, query, body):
    if path.startswith("/to/"):
        code, rest = path[4:].split("/", 1)
        h.reply(b"", int(code), headers={"Location": f"/forms/{rest}" + (f"?{query}" if query else "")})
        return True
    if not path.startswith("/echo/"):
        return False
    sent = {"method": h.command, "query": query, "body": body.decode("utf-8", "replace"), "type": h.headers.get("Content-Type"),
            "origin": h.headers.get("Origin"), "host": h.headers.get("Host")}
    script = path[6:]
    page = f"<!doctype html><title>{script}</title><script>const sent = {json.dumps(sent)};</script><script src=/kit.js></script><script src=/forms/{script}></script>"
    h.reply(page.encode(), ctype="text/html; charset=utf-8")
    return True
