#!/usr/bin/env python3
"""Generate lib/codecs/aac_tables.c: the data tables of the AAC-LC decoder.

  python3 tools/aac_tables.py           regenerate lib/codecs/aac_tables.c
  python3 tools/aac_tables.py --check   verify that the file is up to date

The AAC decoder (lib/codecs/aac.c) is our own code.  Its tables are data
defined by ISO/IEC 14496-3: the scalefactor Huffman codebook (Table 4.A.1), the
eleven spectrum Huffman codebooks (Tables 4.A.2-4.A.12) and the scalefactor
band offsets (Tables 4.129-4.147).  They are read from a transcription under
the MIT licence: the Rust crate oxideav-aac (https://github.com/OxideAV/oxideav-aac,
Copyright (c) 2026 Karpeles Lab Inc., lib/codecs/LICENSE-aac-tables.txt), at a
pinned commit, every file SHA-256 checked.  Only the (length, codeword) pairs
and the offset lists are parsed out of the Rust sources with regular
expressions; nothing from the crate is executed or built.

Every table is checked before it is used:
  * each codebook has the number of entries the standard gives it, every
    codeword fits in its length, no codeword is a prefix of another, and the
    code is complete (Kraft sum exactly 1: a decoder can never get stuck);
  * the band offsets start at 0, rise strictly, and end at 1024 / 128;
  * the band counts match the standard (Table 4.140 etc.: 49 long bands at
    44.1/48 kHz, 14 short bands, ...).
The decoder's host tests then decode real files against ffmpeg.

Output: for each codebook a multi-level lookup table (8-bit first level) of
u32 entries:  leaf      = 0x00LLSSSS  (L: bits used at this level, S: symbol)
              subtable  = 0x80BBOOOO  (B: index bits of the subtable, O: offset)
"""
import argparse
import hashlib
import os
import re
import sys
import urllib.request
from fractions import Fraction

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REPO = "OxideAV/oxideav-aac"
COMMIT = "18f9487887472a32294334b8bd391d8666bf6c57"      # main, 2026-12-13
FILES = {                                                  # pinned 2026-12-22
    "src/spectrum_huffman.rs": "b45fd29be89fe41eac7fe1fe87289ce4b7ba9469b6854e2f50958f437551eae7",
    "src/scale_factor_data.rs": "2448ea29397cbc126ffa98d51dfc9a3bdbe7d8d72684e811a1aca1bda440be5a",
    "src/swb_offset.rs": "574f6a026a690c4dae25771dadca029bf62db4839573a93c01e6f45829aef386",
    "LICENSE": "4ecae6b086e0d2663c8629e7d3d7ab7d8b39958e8853f9e1371159499a0c3bf2",
}
CACHE = os.path.join(ROOT, "tools", "cache", "aac")
OUT = os.path.join(ROOT, "lib", "codecs", "aac_tables.c")
LICENSE_OUT = os.path.join(ROOT, "lib", "codecs", "LICENSE-aac-tables.txt")
ROOT_BITS = 8

# entries per codebook (Table 4.95 and Table 4.A.1)
SIZES = {"SF": 121, 1: 81, 2: 81, 3: 81, 4: 81, 5: 81, 6: 81, 7: 64, 8: 64, 9: 169, 10: 169, 11: 289}
# samplingFrequencyIndex -> number of bands (Tables 4.129-4.147); index 12
# (7350 Hz) uses the 8 kHz tables
NUM_SWB_LONG = [41, 41, 47, 49, 49, 51, 47, 47, 43, 43, 43, 40]
NUM_SWB_SHORT = [12, 12, 12, 14, 14, 14, 15, 15, 15, 15, 15, 15]


def fetch(rel, want):
    path = os.path.join(CACHE, os.path.basename(rel))
    if os.path.exists(path):
        with open(path, "rb") as f:
            data = f.read()
        if hashlib.sha256(data).hexdigest() == want:
            return data.decode()
    url = f"https://raw.githubusercontent.com/{REPO}/{COMMIT}/{rel}"
    print(f"downloading {url}")
    with urllib.request.urlopen(url, timeout=60) as r:
        data = r.read()
    got = hashlib.sha256(data).hexdigest()
    if got != want:
        sys.exit(f"{rel}: SHA-256 mismatch: got {got}, want {want}")
    os.makedirs(CACHE, exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)
    return data.decode()


def codebook(src, name):
    m = re.search(r"const %s: \[\(u8, u(?:16|32)\); \w+\] = \[(.*?)\];" % name, src, re.S)
    if not m:
        sys.exit(f"{name} not found")
    body = re.sub(r"//[^\n]*", "", m.group(1))
    return [(int(a), int(b, 0)) for a, b in re.findall(r"\(\s*(\d+)\s*,\s*(0x[0-9a-fA-F]+|\d+)\s*\)", body)]


def check_code(name, entries, size):
    if len(entries) != size:
        sys.exit(f"{name}: {len(entries)} entries, want {size}")
    seen = {}
    for i, (ln, cw) in enumerate(entries):
        if not 1 <= ln <= 19 or cw >= (1 << ln):
            sys.exit(f"{name}[{i}]: codeword {cw:#x} does not fit {ln} bits")
        seen[(ln, cw)] = i
    if len(seen) != len(entries):
        sys.exit(f"{name}: duplicate codewords")
    # prefix-free: no codeword is the start of a longer one
    for (ln, cw), i in seen.items():
        for l2 in range(1, ln):
            if (l2, cw >> (ln - l2)) in seen:
                sys.exit(f"{name}[{i}]: a longer codeword starts with codeword {seen[(l2, cw >> (ln - l2))]}")
    kraft = sum(Fraction(1, 1 << ln) for ln, _ in entries)
    if kraft != 1:
        sys.exit(f"{name}: Kraft sum {kraft}, the code is not complete")


def build_lookup(entries):
    """multi-level table (see the docstring) as a list of u32"""
    table = []

    def build(codes, bits):
        # codes: list of (remaining length, remaining codeword, symbol)
        base = len(table)
        table.extend([None] * (1 << bits))
        subs = {}
        for ln, cw, sym in codes:
            if ln <= bits:
                pad = bits - ln
                for k in range(1 << pad):
                    table[base + ((cw << pad) | k)] = (ln << 16) | sym
            else:
                head = cw >> (ln - bits)
                subs.setdefault(head, []).append((ln - bits, cw & ((1 << (ln - bits)) - 1), sym))
        for head, sc in sorted(subs.items()):
            sb = min(max(ln for ln, _, _ in sc), ROOT_BITS)
            off = build(sc, sb)
            table[base + head] = 0x80000000 | (sb << 16) | off
        return base

    build([(ln, cw, i) for i, (ln, cw) in enumerate(entries)], ROOT_BITS)
    if any(e is None for e in table) or len(table) > 0xFFFF:
        sys.exit("lookup table build failed")
    return table


def selftest_lookup(name, entries, table):
    """decode every codeword through the table, as lib/codecs/aac.c does"""
    for sym, (ln, cw) in enumerate(entries):
        bits = format(cw, "0%db" % ln) + "0" * 24
        pos, idx_bits, base = 0, ROOT_BITS, 0
        while True:
            e = table[base + int(bits[pos:pos + idx_bits], 2)]
            if e & 0x80000000:
                pos += idx_bits
                idx_bits, base = (e >> 16) & 0x7F, e & 0xFFFF
                continue
            pos += (e >> 16) & 0xFF
            break
        if (e & 0xFFFF) != sym or pos != ln:
            sys.exit(f"{name}: symbol {sym} decodes as {e & 0xFFFF} after {pos} bits")


def offsets(src):
    consts = {}
    for m in re.finditer(r"const (SWB_OFFSET_\w+): &\[u16\] =\s*&\[(.*?)\];", src, re.S):
        consts[m.group(1)] = [int(x) for x in re.findall(r"\d+", re.sub(r"//[^\n]*", "", m.group(2)))]

    def index(name):
        m = re.search(r"pub const %s: \[&\[u16\]; 13\] = \[(.*?)\];" % name, src, re.S)
        if not m:
            sys.exit(f"{name} not found")
        names = re.findall(r"^\s*(SWB_OFFSET_\w+|&\[\]),", m.group(1), re.M)
        return [consts[n] if n != "&[]" else [] for n in names]

    long_, short = index("SWB_OFFSET_LONG_WINDOW"), index("SWB_OFFSET_SHORT_WINDOW")
    for tabs, end, counts, what in ((long_, 1024, NUM_SWB_LONG, "long"), (short, 128, NUM_SWB_SHORT, "short")):
        if len(tabs) != 13:
            sys.exit(f"{what}: {len(tabs)} sampling rates")
        tabs[12] = tabs[11]                      # 7350 Hz uses the 8 kHz table
        for i, t in enumerate(tabs):
            if not t or t[0] != 0 or t[-1] != end or any(b <= a for a, b in zip(t, t[1:])):
                sys.exit(f"{what} offsets of rate index {i} are not 0..{end} rising: {t}")
            if len(t) - 1 != counts[min(i, 11)]:
                sys.exit(f"{what} offsets of rate index {i}: {len(t) - 1} bands, want {counts[min(i, 11)]}")
    return long_, short


def c_array(name, ctype, values, per_line=8, fmt="{}"):
    lines = []
    for i in range(0, len(values), per_line):
        lines.append("    " + ", ".join(fmt.format(v) for v in values[i:i + per_line]) + ",")
    return f"static const {ctype} {name}[{len(values)}] = {{\n" + "\n".join(lines) + "\n};\n"


def generate():
    srcs = {rel: fetch(rel, sha) for rel, sha in FILES.items()}
    books = {"SF": codebook(srcs["src/scale_factor_data.rs"], "HCOD_SF")}
    for n in range(1, 12):
        books[n] = codebook(srcs["src/spectrum_huffman.rs"], f"HCOD{n}")
    out = []
    out.append(f"""/* AAC-LC tables: generated by tools/aac_tables.py, do not edit.
 *
 * ISO/IEC 14496-3 Table 4.A.1 (scalefactors), Tables 4.A.2-4.A.12 (spectrum)
 * and Tables 4.129-4.147 (scalefactor band offsets), as transcribed in
 * {REPO} {COMMIT[:12]} (MIT licence, Copyright (c) 2026 Karpeles Lab Inc.,
 * see LICENSE-aac-tables.txt).  Checked by the generator: entry counts, prefix
 * free, complete (Kraft sum 1), offsets rising to 1024 / 128.
 *
 * Lookup entries: leaf 0x00LLSSSS (L bits used at this level, S symbol),
 * subtable 0x80BBOOOO (B index bits, O offset into the same array); the first
 * level is indexed by the next {ROOT_BITS} bits. */
#include "aac_priv.h"
""")
    names = []
    for key in ["SF"] + list(range(1, 12)):
        entries = books[key]
        name = "hcb_sf" if key == "SF" else f"hcb_{key}"
        check_code(name, entries, SIZES[key])
        table = build_lookup(entries)
        selftest_lookup(name, entries, table)
        out.append(c_array(name, "u32", table, 8, "0x{:08x}"))
        names.append(name)
    out.append("const u32 *const czc_aac_hcb_sf = hcb_sf;\n")
    out.append("const u32 *const czc_aac_hcb[12] = { NULL, " + ", ".join(names[1:]) + " };\n")
    long_, short = offsets(srcs["src/swb_offset.rs"])
    uniq = {}
    for kind, tabs in (("long", long_), ("short", short)):
        for t in tabs:
            key = (kind, tuple(t))
            if key not in uniq:
                uniq[key] = f"swb_{kind}_{len([k for k in uniq if k[0] == kind])}"
                out.append(c_array(uniq[key], "u16", list(t), 16))
    out.append("const u16 *const czc_aac_swb_long[13] = {\n    " +
               ", ".join(uniq[("long", tuple(t))] for t in long_) + ",\n};\n")
    out.append("const u16 *const czc_aac_swb_short[13] = {\n    " +
               ", ".join(uniq[("short", tuple(t))] for t in short) + ",\n};\n")
    out.append("const u8 czc_aac_num_swb_long[13] = { " + ", ".join(str(len(t) - 1) for t in long_) + " };\n")
    out.append("const u8 czc_aac_num_swb_short[13] = { " + ", ".join(str(len(t) - 1) for t in short) + " };\n")
    lic = srcs["LICENSE"]
    lic_txt = (f"The AAC table data in lib/codecs/aac_tables.c (generated by tools/aac_tables.py) is read\n"
               f"from {REPO} at commit {COMMIT},\nunder this licence:\n\n" + lic)
    return "\n".join(out), lic_txt


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--check", action="store_true", help="fail if the generated files are out of date")
    a = ap.parse_args()
    c, lic = generate()
    if a.check:
        for path, want in ((OUT, c), (LICENSE_OUT, lic)):
            have = open(path).read() if os.path.exists(path) else None
            if have != want:
                sys.exit(f"{os.path.relpath(path, ROOT)} is out of date: run tools/aac_tables.py")
        print("aac tables up to date")
        return
    for path, data in ((OUT, c), (LICENSE_OUT, lic)):
        with open(path, "w") as f:
            f.write(data)
    print(f"wrote {os.path.relpath(OUT, ROOT)} ({len(c)} bytes) and {os.path.relpath(LICENSE_OUT, ROOT)}")


if __name__ == "__main__":
    main()
