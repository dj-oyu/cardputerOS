"""/policy?case=N: a page with the policies of CASES[N] in its header; it goes on to the next one.  A case: may eval() work, and the lines."""
from urllib.parse import parse_qs

INLINE, POLICY = "'self' 'unsafe-inline'", "Content-Security-Policy"
CASES = [
    (False, [(POLICY, f"script-src {INLINE}")]),
    (False, [(POLICY, f"default-src {INLINE}")]),
    (True, [(POLICY, f"script-src {INLINE} 'unsafe-eval'")]),
    (True, [(POLICY, f"default-src {INLINE}; script-src {INLINE} 'unsafe-eval'")]),
    (True, [(POLICY, "img-src 'self'")]),
    (True, [(POLICY + "-Report-Only", f"script-src {INLINE}")]),
    (False, [(POLICY, f"script-src {INLINE} 'unsafe-eval'"), (POLICY, f"script-src {INLINE}")]),
]


def answer(h, path, query, body):
    if path != "/policy":
        return False
    n = int(parse_qs(query)["case"][0])
    may, lines = CASES[n]
    after = f"policy?case={n + 1}" if n + 1 < len(CASES) else ""
    page = f"""<!doctype html><meta charset=utf-8><title>Policy {n}</title><script src="../kit.js"></script><script src="_checks.js"></script>
<p id=p onclick="globalThis.pressed = typeof event">x</p><script>checks({str(may).lower()}, "{after}")</script>"""
    h.reply(page.encode(), 200, "text/html; charset=utf-8", lines)
    return True
