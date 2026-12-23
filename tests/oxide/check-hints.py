"""Check the CZC from zcode-fixture.py (TS archive) and optional trace-hints.py log."""
from pathlib import Path
import re, struct, sys

def read(path):
    data = Path(path).read_bytes()
    assert data[:4] == b"CZC1"
    m, j, h, i = struct.unpack_from("<4I", data, 8)
    k = 64 + m + j
    js = data[k-j:k]
    end = k+h
    records = []
    while k < end:
        row, slot = struct.unpack_from("<IB", data, k)
        k += 5
        strings = []
        for _ in range(2):
            n, = struct.unpack_from("<H", data, k)
            k += 2
            strings.append(data[k:k+n].decode())
            k += n
        records.append((row, slot, *strings))
    assert k == end
    return js, records

js, records = read(sys.argv[1])
assert records[-1] == (1, 255, "czc", "graph-v4"), "rebuild stale CZC"
sources = sorted((row, kind[7:]) for row, _, _, kind in records if kind.startswith("source."))
def module(row):
    return max((pair for pair in sources if pair[0] <= row), default=(0, ""))[1]
facts = [(r, name, kind) for r, slot, name, kind in records
         if not slot and kind.startswith(("field.", "op.", "call."))]
hono = [(r, name, kind) for r, name, kind in facts if module(r).startswith("/sd/zhono/")]
fields = {r for r, _, k in hono if k.startswith("field.")}
print(len(records), "records,", len(hono), "Hono facts,", len(fields), "Hono functions with fields")
for path in sorted(set(module(r) for r, _, _ in hono)):
    print(path, sum(module(r) == path for r, _, _ in hono))
assert fields
assert any(name == "@anonymous" and kind.endswith(".n.number") and module(r) == "/sd/XHono.ts"
           for r, name, kind in facts)
for name, kind in zip(("plusI", "plusU", "plusF"), ("Int32Array", "Uint32Array", "Float64Array")):
    assert {s for _, s, n, k in records if n == name and k == kind} == {2, 3, 4}

def audit(log):
    """Correlate CZC facts with each compiled unit and each emitted GetField."""
    from collections import Counter
    units = {}
    pattern = r'UNIT row=(\d+) fn="([^"]*)" ops=(\d+) fields=(\d+) method=(\d+) args=\[([0-9, ]+)\]'
    for r, name, ops, count, method, tags in re.findall(pattern, log):
        row = int(r)
        assert row and row not in units, ("ambiguous unit", row)
        units[row] = name
        expected = [k for line, _, k in facts if line == row]
        assert sum(k.startswith("field.") for k in expected) == int(count), (row, expected)
        mask = sum(bit for bit, op in OP_BITS if "op."+op+".number" in expected)
        assert mask == int(ops), (row, expected)
        targets = [int(k.split(".", 4)[3]) for k in expected
                   if k.startswith("call.") and ".property." in k and k.split(".", 4)[4].startswith("number\t")]
        assert not int(method) or int(method) in targets
        if name == "methods":
            assert int(method) != 0
        args = [0]*8
        for line, slot, _, kind in records:
            if line == row and 0 < slot < 8:
                args[slot] = {"Float64Array": 13, "Int32Array": 14, "Uint32Array": 14}.get(kind, 0)
        assert args == list(map(int, tags.split(","))), (row, args, tags)

    assert len(js.splitlines()) == 1 and js.isascii()
    targets = {}
    for row, _, kind in facts:
        if kind.startswith("field."):
            _, pos, prop, _ = kind.split(".")
            line, column = map(int, pos.split(":"))
            assert line == 1 and column > 0
            assert (row, column) not in targets
            targets[row, column] = prop
    positions = {}
    sites = {}
    for r, ic, src, col in re.findall(r"SITE row=(\d+) ic=(\d+) src=(\d+) col=(\d+)", log):
        key = int(r), int(ic)
        positions[key] = int(col)
        assert key[0] in units and key not in sites
        # This fixture's minified JS is one ASCII line. Never guess a key
        # from a nearby position for computed accesses or destructuring.
        m = re.match(rb"\??\.([a-zA-Z_$][\w$]*)", js[int(col)-1:])
        sites[key] = m[1].decode() if m else "?"
    guards = {}
    for r, ic, attempts, hits in re.findall(r"GUARD row=(\d+) ic=(\d+) attempts=(\d+) hits=(\d+)", log):
        key = int(r), int(ic)
        assert key in sites and key not in guards and 0 <= int(hits) <= int(attempts)
        assert targets.get((key[0], positions[key])) == sites[key], ("guard outside hint", key, sites[key])
        guards[key] = int(attempts), int(hits)

    totals = Counter()
    assert units and len(re.findall(r"UNIT row=", log)) == len(units)
    assert int(re.search(r"JIT built=(\d+)", log)[1]) == len(units)
    for row, name in units.items():
        # Top-level code spans the whole bundle. Its first line is not
        # evidence of ownership by the first module.
        path = "<bundle>" if name == "<eval>" else module(row)
        keys = [key for key in sites if key[0] == row]
        names = [k.split(".")[-2] for r, _, k in facts if row == r and k.startswith("field.")]
        used = [key for key in keys if key in guards]
        assert sum(guards[key][1] for key in used) == sum(n for r, n in slot_hits if r == row)
        details = []
        for key in keys:
            prop = sites[key]
            attempts, hits = guards.get(key, (0, 0))
            details.append(f"{prop}={hits}/{attempts}" if attempts else prop)
            if path.startswith("/sd/zhono/"):
                totals["attempts"] += attempts
                totals["hits"] += hits
                totals["sites"] += 1
                totals["active"] += bool(attempts)

        print(row, path, name or "-", "fields", names, "GetField", *details)
    print("units", len(units), "Hono", dict(totals))
    # Require the actual execution sites, independently of the CZC row keys.
    def check(module_suffix, props):
        candidates = [r for r in units if module(r).endswith(module_suffix)
                      and props <= {sites[k] for k in sites if k[0] == r}]
        assert len(candidates) == 1, (module_suffix, props, candidates)
        row = candidates[0]
        emitted = [k.split(".")[-2] for r, _, k in facts if row == r and k.startswith("field.")]
        assert props - {"length"} <= set(emitted), (row, props, emitted)
        return row, emitted
    ctor, reads = check("/context.ts", {"executionCtx", "env", "notFoundHandler", "path", "matchResult"})
    assert len(reads) == 5 and len([k for k in sites if k[0] == ctor]) == 5
    assert all(guards[k][1] > 0 for k in sites if k[0] == ctor)
    reasons = Counter()
    for line in log.splitlines():
        if f"GUARD row={ctor} " not in line:
            continue
        values = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", line)}
        assert sum(values[k] for k in ("cold", "epoch", "shape", "other", "hits")) == values["attempts"]
        assert values["relocated"] <= values["epoch"]
        # Every field invalidation must have at least one relevant cause.
        # Several reallocations can occur between two calls.
        assert values["epoch"] <= sum(values[k] for k in ("gc", "arena", "values"))
        for k in ("gc", "arena", "values"):
            assert values[k] <= values["epoch"]
        reasons.update({k:v for k,v in values.items() if k not in ("row", "ic")})
    print("Context totals", dict(reasons))
    check("/hono-base.ts", {"getPath", "router"})
    check("/hono-base.ts", {"method"})
    check("/hono-base.ts", {"_basePath", "routes"})
    check("/utils/url.ts", {"url", "length"})
    check("/pattern-router/router.ts", {"groups", "length"})
    check("/XHono.ts", {"fetch", "body"})
    assert all(sites[k] not in {"exec", "charCodeAt", "length", "indexOf"} for k in guards)
    assert any(sites[k] == "groups" for k in guards)
    assert sum(sites[k] == "_basePath" for k in guards) == 2
    callbacks = {r for r, n, k in facts if n == "@anonymous" and k.endswith(".n.number")
                 and module(r) == "/sd/XHono.ts"}
    assert len(callbacks) == 2 and callbacks <= units.keys()
    for row in callbacks:
        assert {sites[k] for k in guards if k[0] == row} == {"env", "n"}

OP_BITS = [(1, "add"), (2, "xor"), (4, "or"), (8, "sub")]
if len(sys.argv) > 2:
    log = Path(sys.argv[2]).read_text(errors="replace")
    assert "hono-oxide-ok 60" in log and re.search(r"oxide end peak=\d+ live=0", log)
    slot_hits = [(int(r), int(n)) for r, n in re.findall(r"SLOTS row=(\d+) hits=(\d+)", log)]
    audit(log)

if len(sys.argv) > 3:
    old, baseline = read(sys.argv[3])
    assert old == js
    print("identical JS,", len(baseline), "baseline records")
