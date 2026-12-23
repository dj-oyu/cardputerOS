"""python3 tests/oxide/call-stats.py XHono.ts.czc calls.log"""
import ast
import csv
import json
import runpy
import sys
from collections import Counter
from pathlib import Path

log = Path(sys.argv.pop())
text = log.read_text(errors="replace")
assert "calls-ok" in text and " live=0" in text
czc = runpy.run_path(str(Path(__file__).with_name("check-hints.py")))
module = czc["module"]
records = {}
for owner, slot, _, kind in czc["records"]:
    if slot or not kind.startswith("call."):
        continue
    _, pos, form, target, detail = kind.split(".", 4)
    result, params = detail.split("\t", 1)
    name, arguments = json.loads(params)
    records[owner, pos] = int(target), form, name, result, arguments
matched = {}
routes = "ping edit num field method f i u wrong verify".split()
bodies, sites, hits, edges = {}, {}, {}, []
for line in text.splitlines():
    if not line.startswith("oxide "):
        continue
    tag, *v = line[6:].split()
    if tag == "BODY":
        row, *info = map(int, v[:13])
        assert row and row not in bodies
        bodies[row] = info
    elif tag == "CALLPC":
        sites[int(v[0]), int(v[1])] = v[2], int(v[3]), int(v[4])
    elif tag == "CALLHINT":
        row, pc, line, col, target = map(int, v)
        info = records[row, f"{line}:{col}"]
        assert info[0] == target and (row, pc) not in matched
        matched[row, pc] = info
    elif tag == "INLINE":
        hits[int(v[0]), int(v[1])] = sum(ast.literal_eval(" ".join(v[2:])))
    elif tag == "EDGE":
        edges.append((*map(int, v[:3]), v[3], int(v[4]), ast.literal_eval(" ".join(v[5:]))))

totals, blocked, alone = Counter(), Counter(), Counter()
out = log.with_suffix(".csv")
with out.open("w", newline="") as f:
    w = csv.writer(f)
    w.writerow(["category","source","row","pc","column","opcode","target","target_row",
                "calls","inline","argc","params","bytecodes","caller_methods","handlers",
                "spill","two_i32","failed_checks","target_hint","form","callee","result","arguments",*routes])
    for row, pc, dst, native, argc, counts in edges:
        assert row in bodies and (dst in bodies or native != "-")
        n = sum(counts[:-1])
        implicit = pc == 2**64-1
        op, col, base = ("implicit", "", 0) if implicit else sites[row,pc]
        category = "app"
        if module(row).startswith("/sd/zhono/"):
            category = ("builtin" if not dst else "callback" if not module(dst).startswith("/sd/zhono/")
                        else "implicit" if implicit else "internal")
        totals[category] += n
        info = matched.get((row, pc))
        if info:
            totals[category+"_hinted"] += n
            if info[0]:
                totals[category+"_resolved"] += n
                if info[0] != dst:
                    totals[category+"_mismatch"] += n
        methods, hint = bodies[row][1:3]
        size = params = handlers = spill = ""
        failures = {}
        if dst:
            size, _, method, ops, fields, params, handlers, spill, head, ret, chain, support = bodies[dst]
            if not implicit:
                failures = dict(opcode=op!="CallMethod", arithmetic_target=hint!=dst,
                                caller_sites=methods!=1, base=base>252, argc=argc!=2,
                                params=params!=2, handlers=bool(handlers), spill=bool(spill),
                                wide=not (ops or fields or method), length=not 3<=size<=10,
                                head=not head, result=not ret, chain=not chain, ops=not support)
        bad = [k for k,v in failures.items() if v]
        if category == "internal":
            for k in failures:
                blocked[k] += n if failures[k] else 0
                alone[k] += n if bad == [k] else 0
            if argc == 2:
                totals["two_args"] += n
                totals["two_ints"] += counts[-1]
        # Hits are indexed by site. Never attribute a polymorphic site's hits to one target.
        hit = hits.get((row,pc),0)
        if hit:
            assert not bad and hit <= counts[-1] and sum(e[:2]==(row,pc) for e in edges)==1
        totals[category+"_inline"] += hit
        w.writerow([category,module(row),row,"" if implicit else pc,col,op,module(dst) or native,
                    dst,n,hit,argc,params,size,methods,handlers,spill,counts[-1]," ".join(bad),*(info or [""]*5),*counts[:-1]])
assert totals["internal"] and totals["app_inline"] and len(routes)==10
assert totals["internal_hinted"] == totals["internal"] == 2400
assert totals["internal_resolved"] >= 1200 and totals["internal_mismatch"] == 0
assert totals["builtin_hinted"] == totals["builtin"] == 11160
assert totals["callback_hinted"] == totals["callback"] == 600
# Count all compiled sites separately from executed edges. The synthetic
# bundle wrapper shares the first module's source range.
units = {r for r in bodies if module(r).startswith("/sd/zhono/")}
for line in text.splitlines():
    if line.startswith("oxide BODY ") and line.endswith('"<eval>"'):
        units.discard(int(line.split()[2]))
static = {s for s in sites if s[0] in units}
print("Hono compiled sites", len(static.intersection(matched)), "/", len(static))
print(totals)
print("check: blocked, blocked by this alone")
for k in blocked:
    print(k, blocked[k], alone[k])
print(out)
