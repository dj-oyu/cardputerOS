"""Inspect or compare CardputerOS shader cache dumps without executing them.

Static counts refer to encoded instructions, not dynamic execution frequencies.
See docs/modules/shcache.md for the record format and metric definitions.
"""
import argparse
import csv
import hashlib
import struct
from pathlib import Path

HEADER = struct.Struct("<8s6I")
ENTRY = struct.Struct("<Q16I")
INS = struct.Struct("<BBBBiiii")
MAX_BYTES = 16 << 20
KINDS = ("qpu", "vertex-ir", "fragment-ir", "linked-cs", "linked-vs", "linked-fs")
KEY = ("kind", "source_id", "source_bytes", "variant")
OPS = ("nop mov fadd fsub fmin fmax maxabs ftoi itof iadd and or xor fmul "
       "rcp rsq exp2 log2 byte sel tex cube unif vary loop endloop skip endskip alpha color").split()


def ir_cost(data):
    """lib/tgl/shader_tidy.c sl_cost. Include maximum loop trips."""
    total, mult, stack = 0, 1, []
    for op, _, _, pad, _, _, _, trips in INS.iter_unpack(data):
        if pad or op >= len(OPS):
            raise ValueError("invalid IR record")
        name = OPS[op]
        if name == "loop":
            if trips < 0:
                raise ValueError("negative loop bound")
            stack.append(mult)
            mult = min(mult * trips, 1 << 24)
        if name in ("skip", "endloop"):
            weight = 5
        elif name in ("tex", "cube"):
            weight = 8
        elif name in ("rcp", "rsq", "exp2", "log2", "sel"):
            weight = 2
        elif name in ("loop", "endskip", "nop"):
            weight = 0
        else:
            weight = 1
        total += weight * mult
        if name == "endloop":
            if not stack:
                raise ValueError("unexpected endloop")
            mult = stack.pop()
    if stack:
        raise ValueError("unterminated loop")
    return min(total, 0xffffffff)


def analyze_code(data):
    """Decode the VideoCore IV fields from drivers/vc/v3d_shaders.h."""
    active = dual = nop = branch = ldi = delay_slots = filled = 0
    tmu = sfu = trigger = 0
    # Static word distances for the compiler's FIFO-ordered TMU stream.
    # These describe scheduling, not elapsed cycles or dynamic branch paths.
    pending = [[], []]
    peak = immediate_loads = gap_words = 0
    acquire = span = None
    delay_end = 0
    for pc, (word,) in enumerate(struct.iter_unpack("<Q", data)):
        sig = word >> 60
        if sig == 15:  # Branch immediates overlap the ALU fields.
            branch += 1
            delay_end = pc + 4
            continue
        immediate = sig == 14
        ldi += immediate
        ca, cm = word >> 49 & 7, word >> 46 & 7
        add, mul = word >> 24 & 31, word >> 29 & 7
        use_add = bool(ca and add and not immediate)
        use_mul = bool(cm and mul and not immediate)
        active += use_add or use_mul
        dual += use_add and use_mul
        nop += sig == 1 and not add and not mul
        if pc < delay_end:
            delay_slots += 1
            filled += use_add or use_mul or immediate
        if sig == 4:
            acquire = pc
        elif sig == 5 and acquire is not None:
            span = pc - acquire + 1
            acquire = None
        if sig in (10, 11):
            fifo = pending[sig - 10]
            if fifo:
                gap = pc - fifo.pop(0) - 1
                immediate_loads += gap == 0
                gap_words += gap
            tmu += 1
        for dst, cond in ((word >> 38 & 63, ca), (word >> 32 & 63, cm)):
            if cond:  # Include immediate writes and exclude condition NEVER.
                sfu += 52 <= dst <= 55
                if dst in (56, 60):
                    trigger += 1
                    fifo = pending[(dst - 56) // 4]
                    fifo.append(pc)
                    peak = max(peak, len(fifo))
    return dict(words=len(data) // 8, active=active, dual=dual,
                dual_pct=round(100 * dual / active, 3) if active else None,
                nop=nop, branches=branch, delay_slots=delay_slots, delay_filled=filled,
                load_imm=ldi, sfu_writes=sfu, tmu_requests=trigger, tmu_loads=tmu,
                tmu_peak_pending=peak, tmu_adjacent_loads=immediate_loads,
                tmu_gap_words=gap_words, scoreboard_span_words=span)


def parse(data):
    if not HEADER.size <= len(data) <= MAX_BYTES:
        raise ValueError("bad file size")
    magic, size, count, hits, misses, retained, reserved = HEADER.unpack_from(data)
    if magic != b"CZSHC001" or size != len(data) or count > 128 or reserved:
        raise ValueError("invalid dump header")
    cursor = HEADER.size
    rows = {}

    def take(n):
        nonlocal cursor
        if n > len(data) - cursor:
            raise ValueError("truncated entry")
        cursor += n
        return data[cursor-n:cursor]

    for _ in range(count):
        header = take(ENTRY.size)
        (ident, kind, length, raw, ir, pre, nk, words, plain, cost, nv, uniforms,
         inputs, lookups, own, pad1, pad2) = ENTRY.unpack(header)
        if (kind >= len(KINDS) or pad1 or pad2 or words > 4096 or plain > 4096 or
                bool(words) != (kind not in (1, 2)) or (plain and kind) or
                (kind >= 3 and any((raw, ir, pre, nk)))):
            raise ValueError("invalid shader header")
        start = cursor
        raw_cost = ir_cost(take(raw * INS.size))
        ir_cost(take(ir * INS.size))
        ir_cost(take(pre * INS.size))
        take(nk * 4)
        metadata = hashlib.sha256(header[16:32] + header[40:] + data[start:cursor]).hexdigest()
        info = dict(raw=raw, ir=ir, pre=pre, constants=nk, raw_cost=raw_cost, cost=cost,
                    values=nv, uniforms=uniforms, inputs=inputs, lookups=lookups, own=own)
        if kind >= 3:
            metadata = ""  # Linked QPU records contain no IR.
        variants = [("code", words)] if words else [("ir", 0)]
        if plain:
            variants.append(("plain", plain))
        for variant, n in variants:
            key = (KINDS[kind], f"0x{ident:016x}", length, variant)
            if key in rows:
                raise ValueError(f"duplicate shader identity {key}")
            code = take(n * 8)
            metrics = analyze_code(code) if code else {}
            rows[key] = dict(info, **metrics, ir_sha256=metadata,
                             code_sha256=hashlib.sha256(code).hexdigest() if code else "")
    if cursor != len(data):
        raise ValueError("extra bytes after entries")
    return dict(entries=count, hits=hits, misses=misses, retained=retained), rows


def compare(before, after):
    results = {}
    for key in sorted(before.keys() | after.keys()):
        a, b = before.get(key, {}), after.get(key, {})
        status = ("added" if not a else "removed" if not b else
                  "same" if a == b else "changed")
        delta = dict(status=status)
        for part in ("ir", "code"):
            field = part + "_sha256"
            if a and b and a[field] and b[field]:
                delta[part + "_changed"] = int(a[field] != b[field])
        for field in sorted(a.keys() | b.keys()):
            old, new = a.get(field), b.get(field)
            delta["before_" + field] = old
            delta["after_" + field] = new
            if not field.endswith("sha256") and field != "source_label":
                delta["delta_" + field] = round(new - old, 3) if None not in (new, old) else None
        results[key] = delta
    return results


def source_key(data):
    h = 14695981039346656037
    for byte in data:
        h = ((h ^ byte) * 1099511628211) & 0xffffffffffffffff
    return f"0x{h:016x}", len(data)


def zclaw_labels():
    """Read only the source enumerator. No compilation or shader execution."""
    from shader_pack import shaders
    names = ["cat.steam", "cat.room", "cat.vertex", "cat.fragment", "fox.vertex"]
    for part in ("landscape0", "landscape1", "landscape2", "stamp", "sheet",
                 "mirror", "black", "wake"):
        names.extend(f"fox.{part}.{mode}" for mode in ("vm", "fullscreen", "fragment"))
    sources = list(shaders())
    if [kind for kind, _ in sources] != [0, 0, 1, 2, 1] + [0, 0, 2] * 8:
        raise ValueError("unexpected shader pack layout")
    labels = {(KINDS[kind], *source_key(data)): name
              for (kind, data), name in zip(sources, names)}
    # cat.vertex and cat.fragment connect a single varying vec3 rgb.
    vs, fs = sources[2][1], sources[3][1]
    key = struct.pack("<II32s", len(vs), len(fs), bytes(range(3))) + vs + fs
    for kind in KINDS[3:]:
        labels[kind, *source_key(key)] = "cat." + kind
    return labels


def report(path, labels):
    with path.open("rb") as source:
        stats, rows = parse(source.read(MAX_BYTES + 1))
    print(path, *(f"{k}={v}" for k, v in stats.items()))
    print("kind        source_id          bytes variant    raw     ir    pre  words   dual  active   nop   br  SFU  TMU")
    for key, r in sorted(rows.items()):
        label = labels.get(key[:3], "")
        if labels:
            r["source_label"] = label
        print("%-11s %s %5d %-7s" % key, *(str(r.get(c, "-")).rjust(w) for c, w in zip(
            "raw ir pre words dual active nop branches sfu_writes tmu_loads".split(),
            [6, 6, 6, 6, 6, 7, 5, 4, 4, 4])), label)
    for group in sorted({(k[0], k[3]) for k in rows}):
        items = [r for k, r in rows.items() if (k[0], k[3]) == group]
        sums = {f: sum(r[f] for r in items) for f in ("raw", "ir", "pre", "words", "dual",
                "active", "nop", "branches", "sfu_writes", "tmu_loads") if f in items[0]}
        if sums.get("active"):
            sums["dual_pct"] = round(100 * sums["dual"] / sums["active"], 2)
        print("/".join(group), f"count={len(items)}", *(f"{k}={v}" for k, v in sums.items()))
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    commands = ap.add_subparsers(dest="cmd", required=True)
    for cmd in ("analyze", "compare"):
        p = commands.add_parser(cmd)
        p.add_argument("snapshot", type=Path)
        if cmd == "compare":
            p.add_argument("after", type=Path)
        p.add_argument("--csv", type=Path)
        p.add_argument("--zclaw", action="store_true",
                       help="label exact ZClaw sources from tools/shader_pack.py (run at repo root)")
    args = ap.parse_args()
    try:
        labels = zclaw_labels() if args.zclaw else {}
        rows = report(args.snapshot, labels)
        if args.cmd == "compare":
            rows = compare(rows, report(args.after, labels))
            print("Comparison (after minus before)")
            for key, row in rows.items():
                if row["status"] != "same":
                    print(*key, row["status"], *(f"{k}={v:+}" for k, v in row.items()
                                                  if (k.startswith("delta_") or k.endswith("_changed")) and v))
            print(*(f"{status}={sum(r['status'] == status for r in rows.values())}"
                    for status in ("same", "changed", "added", "removed")))
        if args.csv:
            if any(args.csv.resolve() == p.resolve() for p in
                   [args.snapshot, getattr(args, "after", args.snapshot)]):
                ap.error("CSV must differ from input files")
            fields = list(dict.fromkeys(f for row in rows.values() for f in row))
            with args.csv.open("w", newline="", encoding="utf-8") as f:
                writer = csv.DictWriter(f, fieldnames=[*KEY, *fields])
                writer.writeheader()
                for key, row in sorted(rows.items()):
                    writer.writerow(dict(zip(KEY, key), **row))
    except (OSError, ValueError) as e:
        ap.error(str(e))


if __name__ == "__main__":
    main()
