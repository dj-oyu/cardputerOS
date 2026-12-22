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
sources = sorted((row, kind[7:]) for row, _, _, kind in records if kind.startswith("source."))
def module(row):
    return max((pair for pair in sources if pair[0] <= row), default=(0, ""))[1]
facts = [(r, name, kind) for r, slot, name, kind in records
         if not slot and kind.startswith(("field.", "op.", "method."))]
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
if len(sys.argv) > 2:
    log = Path(sys.argv[2]).read_text(errors="replace")
    assert "hono-oxide-ok 30" in log and re.search(r"oxide end peak=\d+ live=0", log)
    hits = [(int(r), int(n)) for r, n in re.findall(r"SLOTS row=(\d+) hits=(\d+)", log)
            if int(r) in fields and int(n)]
    print("Hono guarded slot hits", sum(n for _, n in hits), hits)
    assert hits
if len(sys.argv) > 3:
    old, baseline = read(sys.argv[3])
    assert old == js
    print("identical JS,", len(baseline), "baseline records")
