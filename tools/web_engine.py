#!/usr/bin/env python3
"""Build the page renderer of the Web app (lib/web), a static library written in Blood.

  python3 tools/web_engine.py build            for the kernel -> build/web-engine/czweb.a
  python3 tools/build.py ... --web build/web-engine/czweb.a
  python3 tools/web_engine.py test             for this PC, and run tests/host/web on it

Linux x86-64 only (WSL works), with clang 18 or later, git and an aarch64 objcopy (CROSS, as for
tools/build.py).  About 2 GB of RAM and 15 s.

This is the one place where a downloaded program runs on the host (AGENTS.md rule 4): the Blood
compiler, a release with a pinned SHA-256.  The packages it compiles are those of blood-browser at a
pinned commit (git checks the contents against it) plus lib/web/blood.  Nothing of blood-browser runs
on the host, except the renderer itself in `test`.  Everything lands in tools/cache/web-engine
(--cache DIR: elsewhere, e.g. on WSL's own disk, which is much faster).
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tarfile
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BLOOD = "0.0.21"                       # the version blood-browser asks for
BLOOD_URL = f"https://github.com/anomalyco/blood/releases/download/v{BLOOD}/blood-{BLOOD}-linux-x86_64.tar.gz"
BLOOD_SHA256 = "d04da5052614a835d88a8b8f8e6a49d1a0351bdb8d20b0428f71d397247ab53c"
BROWSER_URL = "https://github.com/context-dot-dev/blood-browser"
BROWSER_COMMIT = "5be02c6983c6550d00ddf0f5f15f11f7e05e67ec"
# The library's heap goes through lib/web/posix.c: a limit, accounting, and a chance for other threads.
# What a page from anywhere may cost.  The kernel stops when nobody else gets the CPU for 10 s, and only allocations of the
# renderer give it away: an SVG of a few kilobytes that draws itself again and again took a minute (tests/host/web/display_test.c).
SHOWN = """/// Paint the copy of a picture, if it is upright, whole and on whole pixels of the screen.
priv fn paint_shown(mut p: Painter, mut db: fonts.FontDb, images: Images, ix: u32, dst: base.Rect, part: base.Rect, q: raster.Sampling, alpha: f32) -> bool {
    if !(q is .Smooth) || part.x != 0.0 || part.y != 0.0 || part.w != 1.0 || part.h != 1.0 { return false }
    let m = p.c.canvas.transform()
    if m.b != 0.0 || m.c != 0.0 || !(m.a > 0.0) || !(m.d > 0.0) { return false }
    let at = m.apply(dst.x, dst.y)
    let x = at.x.round(); let y = at.y.round()
    let w = (dst.w * m.a).round(); let h = (dst.h * m.d).round()
    if !((at.x - x).abs() < 0.001 && (at.y - y).abs() < 0.001 && (dst.w * m.a - w).abs() < 0.001 && (dst.h * m.d - h).abs() < 0.001) { return false }
    if !(w >= 1.0 && h >= 1.0 && w * h <= 100_000.0) { return false }
    let wide = w.to_u32(); let high = h.to_u32()
    match images.items[ix] {
        .Pixels(b) => if b.w == wide && b.h == high { return false }
        .Encoded(_) => {}
        .Vector(_) => {}
        _ => return false
    }
    let seen = false
    let ready = false
    if p.cache.shown.get_view(ix) is .Some(k) {
        seen = k.w == wide && k.h == high
        ready = seen && k.bm.w > 0
    }
    if !seen {
        p.cache.shown.insert(ix, Shown { w: wide, h: high, bm: raster.Bitmap { w: 0, h: 0, px: [] } })
        return false
    }
    let whole = rect(0.0, 0.0, w, h)
    if !ready {
        if images.items[ix] is .Encoded(e) { decode_once(mut p, ix, e, dst, part) }
        let to = raster.Canvas.new(wide, high)
        match images.items[ix] {
            .Vector(d) => {
                // As tile_block() paints aside.
                let sub = Painter {
                    c: Device { canvas: move to }, cache: std.mem.replace(mut p.cache, Cache.new()), m: base.IDENTITY
                    cull: whole, states: [], depth: p.depth, text_mask: false,
                    in_foreign: p.in_foreign, foreign_budget: p.foreign_budget
                }
                paint_vector(mut sub, mut db, images, ix, d, whole, part)
                p.foreign_budget = sub.foreign_budget
                p.cache = move sub.cache
                to = move sub.c.canvas
            }
            .Pixels(b) => draw_bitmap(mut to, b, whole, part, q, 1.0)
            _ => if p.cache.decoded.get_view(ix) is .Some(b) { draw_bitmap(mut to, b, whole, part, q, 1.0) }
        }
        p.cache.shown_pixels += wide.to_u64() * high.to_u64()
        if p.cache.shown_pixels > 400_000 { p.cache.shown.clear(); p.cache.shown_pixels = wide.to_u64() * high.to_u64() }
        p.cache.shown.insert(ix, Shown { w: wide, h: high, bm: to.finish() })
    }
    p.c.canvas.set_transform(base.IDENTITY)
    if p.cache.shown.get_view(ix) is .Some(k) { draw_bitmap(mut p.c.canvas, k.bm, rect(x, y, w, h), part, q, alpha) }
    p.c.canvas.set_transform(m)
    true
}

"""
GROWN = """/// Tiles smaller than a pixel of the screen, as one that fills it: parts of a tile at its edge would leave seams.
priv fn whole_pixels(t: Tiling, m: base.Affine) -> Tiling {
    if m.b != 0.0 || m.c != 0.0 || !(m.a > 0.0) || !(m.d > 0.0) { return t }
    let kx = if t.repeat_x && t.step_x * m.a < 1.0 { 1.0 / (t.step_x * m.a) } else { 1.0 }
    let ky = if t.repeat_y && t.step_y * m.d < 1.0 { 1.0 / (t.step_y * m.d) } else { 1.0 }
    if !std.f32.is_finite(kx * ky) { return t }
    Tiling { tile: rect(t.tile.x, t.tile.y, t.tile.w * kx, t.tile.h * ky), step_x: t.step_x * kx, step_y: t.step_y * ky, repeat_x: t.repeat_x, repeat_y: t.repeat_y }
}

"""
PATCHES = [
    # Tiles smaller than a pixel: 256 x 256 copies of the picture were drawn for each layer, and rounding left nothing of most of them.
    # Now one copy stands for as many tiles as fill a pixel, which gives their mean colour, and 32 x 32 copies of any small tile make a block.
    ("paint/background.blood", "    let first_x: f32 = 0.0\n", "    let t = whole_pixels(t, p.m)\n    let first_x: f32 = 0.0\n"),
    ("paint/background.blood", "/// How many copies of a `d`-pixel tile to join", GROWN + "/// How many copies of a `d`-pixel tile to join"),
    ("paint/background.blood", "    let k = unit * max2(std.f32.floor(256.0 / max2(d * unit, 1.0)), 1.0)\n",
     "    let k = unit * max2(std.f32.floor(min2(256.0 / max2(d * unit, 1.0), 32.0 / unit)), 1.0)\n"),
    # The parts of one SVG that are drawn, copies by <use> counted: 100000, with nothing in between.  A large allocation
    # makes room for others (lib/web/posix.c); small ones come from the pools of the library.
    ("paint/svg.blood", "let budget: u32 = 100_000", "let budget: u32 = 30_000"),
    ("paint/render.blood", "let budget: u32 = 100_000", "let budget: u32 = 30_000"),
    ("paint/svg.blood", "    budget -= 1\n    let d = g.d\n    if !(d.nodes",
     "    budget -= 1\n    if budget & 63 == 0 { p.breath = Vec.zeroed_u8(65_536) }\n    let d = g.d\n    if !(d.nodes"),
    ("paint/render.blood", "    foreign_budget: u64 = 524288\n", "    foreign_budget: u64 = 524288\n    breath: Vec<u8> = []\n"),
    # A font unpacked, of 2 MB at the most: 64 MB.
    ("fonts/woff.blood", "priv const WEB_LIMIT: u64 = 67_108_864", "priv const WEB_LIMIT: u64 = 8_388_608"),
    # The index of ids instead of a walk through the document for every reference; 64 elements with one id are enough.
    ("paint/svg.blood", "    let at = tree\n    while at.is_some() {\n        if d.nodes[at.ix].id == a { return at }\n        at = d.next_in(at,tree)\n    }\n    base.NO_NODE\n",
     "    if a.ix >= d.id_heads.len() { return base.NO_NODE }\n    let at = d.id_heads[a.ix]\n    for _i in 0u64..64 {\n        if at.is_none() { return d.by_id(tree,a) }\n"
     "        at = d.nodes[at.ix].id_next\n    }\n    base.NO_NODE\n"),
    # Pictures that do not change are scaled (and decoded, or drawn if they are SVG files) once and not for every frame: from the second time on, a copy
    # in the pixels of the screen is kept.  The first time only leaves a note, so what changes all the time costs nothing more.
    ("paint/render.blood", "    priv pending: Map<u32,Decoded> = Map.new()\n",
     "    priv pending: Map<u32,Decoded> = Map.new()\n    pub shown: Map<u32, Shown> = Map.new()\n"
     "    /// Of all copies made since `shown` was last emptied.\n    pub shown_pixels: u64 = 0\n"),
    ("paint/render.blood", "pub fn Cache.new() -> Cache {",
     "/// A picture of `w` x `h` pixels of the screen; the bitmap is empty until it was painted twice.\n"
     "pub struct Shown { w: u32, h: u32, bm: raster.Bitmap }\n\npub fn Cache.new() -> Cache {"),
    ("paint/picture.blood", "alpha)); return }\n    match images.items[ix] {\n", "alpha)); return }\n"
     "    if paint_shown(mut p, mut db, images, ix, dst, part, q, alpha) { return }\n    match images.items[ix] {\n"),
    ("paint/picture.blood", "priv fn draw_bitmap(", SHOWN + "priv fn draw_bitmap("),
    # Hinting first asks which script each glyph is of: for each face of each page all characters of 9 scripts, 11,000 and more searches in the
    # character map.  Only those that the font has, from its index, in the same order; the index of a symbol font has other characters.
    ("fonts/autofit.blood", "    if fitter.scripts.is_empty() {\n",
     "    if fitter.scripts.is_empty() {\n        let all: Vec<u32> = [0, 0x10FFFF]\n"
     "        let have: view Vec<u32> = if face.font.symbol { all } else { db.entries[face.entry.to_u64()].info.coverage }\n"),
    ("fonts/autofit.blood", "            for r in list[i].ranges {\n                for ch in r.0..r.1 + 1 {\n",
     "            for r in list[i].ranges { for k in first_run(have, r.0)..have.len() / 2 {\n                if have[k * 2] > r.1 { break }\n"
     "                for ch in std.num.max(r.0, have[k * 2])..std.num.min(r.1, have[k * 2 + 1]) + 1 {\n"),
    ("fonts/autofit.blood", "                    count += 1\n                }\n            }\n", "                    count += 1\n                }\n            } }\n"),
    ("fonts/autofit.blood", "        for ch in 0x530u32..0x2FFF {\n            let g = glyph_for(d, face.font, ch)\n"
     "            if g != 0 && !fitter.scripts.contains(g) { fitter.scripts.insert(g, 255); others += 1 }\n        }\n",
     "        for k in first_run(have, 0x530)..have.len() / 2 {\n            if have[k * 2] >= 0x2FFF { break }\n"
     "            for ch in std.num.max(0x530u32, have[k * 2])..std.num.min(0x2FFEu32, have[k * 2 + 1]) + 1 {\n                let g = glyph_for(d, face.font, ch)\n"
     "                if g != 0 && !fitter.scripts.contains(g) { fitter.scripts.insert(g, 255); others += 1 }\n            }\n        }\n"),
    ("fonts/autofit.blood", "/// The outline of a glyph fitted at `size` pixels per em, in ems.",
     "/// The first of `runs` (pairs, in order) that ends at `c` or after it.\npriv fn first_run(runs: Vec<u32>, c: u32) -> u64 {\n    let lo: u64 = 0\n    let hi = runs.len() / 2\n"
     "    while lo < hi {\n        let mid = (lo + hi) / 2\n        if runs[mid * 2 + 1] < c { lo = mid + 1 } else { hi = mid }\n    }\n    lo\n}\n\n"
     "/// The outline of a glyph fitted at `size` pixels per em, in ems."),
    # The font on the card for all text of pages that name no font there is (lib/web/blood/session.blood).
    ("fonts/db.blood", "/// Learn what a file holds without keeping its bytes.",
     "/// Does a face of this file have the character?\npub fn FontDb.file_covers(db: FontDb, path: str, ch: u32) -> bool {\n    let .Some(ix) = db.by_path.lookup_str(path) else { return false }\n"
     "    for e in db.entries { if e.file == ix && e.info.covers(ch) { return true } }\n    false\n}\n\n"
     "/// The faces of this file are the standard font from now on. Others are used for characters they lack.\npub fn FontDb.prefer(mut db: FontDb, path: str) {\n"
     "    let .Some(ix) = db.by_path.lookup_str(path) else { return }\n    let own: Vec<u32> = []\n"
     "    for i in 0..db.entries.len() { if db.entries[i].file == ix { own.push(i.to_u32()) } }\n"
     "    if own.is_empty() { return }\n    db.by_family.insert(\"serif\", move own)\n    db_changed(mut db)\n}\n\n"
     "/// The bytes of a file, for another database: this one cannot use it any more.\npub fn FontDb.take_file(mut db: FontDb, path: str) -> Vec<u8> {\n"
     "    let .Some(ix) = db.by_path.lookup_str(path) else { return [] }\n    std.mem.take(mut db.files[ix.to_u64()].data)\n}\n\n"
     "/// Learn what a file holds without keeping its bytes."),
    # Outlines of kanji are not hinted up to 18 px, as Chrome does it for the two Noto fonts: a quarter of the time of a page of text, and little
    # to see.  The kernel's own font keeps it: its pixels have to stay on those of the screen.
    ("paint/grid_fit.blood", "    if std.os.target() is .MacOs { return false }\n    for name in info.families {\n"
     "        if name.contains(\"Noto Sans CJK JP\") || name.contains(\"Noto Serif CJK JP\") { return true }\n    }\n    false\n",
     "    for name in info.families { if name == \"Built-in Japanese\" { return false } }\n    true\n"),
    # What a closed <details> hides must not get boxes because the element got a ::before or ::after (homeward() knows that already).
    ("layout/resume.blood", "    if key.1 is .Before | .After && closed(t,k,n) {", "    if key.1 is .Before | .After && !d.is_element(n,base.atom.DETAILS) && closed(t,k,n) {"),
    # A layout done in part leaves new boxes at the end of the list: in the order of the tree instead of their numbers.
    ("paint/scene.blood", "    for b in 0u32..tree.boxes.len().to_u32() {\n        for l in tree.boxes[b].lines_from",
     "    for at in 0..sc.order.len() {\n        let b = sc.order[at]\n        for l in tree.boxes[b].lines_from"),
    # A <select> is as wide as its options, hidden ones too: what changes in it counts whatever its styles say.
    ("layout/resume.blood", "    if x.at.ix < was.len() && d.is_connected(x.at) && stays_hidden(d,s,was,x.at) { return true }",
     "    if x.at.ix < was.len() && d.is_connected(x.at) && stays_hidden(d,s,was,x.at) && !(enclosing(t,d,x.at) is .Control) { return true }"),
]
# These are lib/web/posix.c's: they count, and they work on every core.
OURS = ["malloc", "calloc", "realloc", "free", "posix_memalign", "write", "printf", "dprintf", "putchar", "fflush"]


def run(cmd, **kw):
    r = subprocess.run(cmd, **kw)
    if r.returncode:
        sys.exit(f"failed ({r.returncode}): {' '.join(cmd)}")


def compiler(cache):
    dest = os.path.join(cache, f"blood-{BLOOD}")
    if os.path.exists(os.path.join(dest, "blood")):
        return dest
    tgz = os.path.join(cache, os.path.basename(BLOOD_URL))
    if not os.path.exists(tgz):
        print(f"downloading {BLOOD_URL}")
        with urllib.request.urlopen(BLOOD_URL, timeout=120) as r, open(tgz + ".part", "wb") as f:
            shutil.copyfileobj(r, f)
        os.replace(tgz + ".part", tgz)
    h = hashlib.sha256()
    with open(tgz, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    if h.hexdigest() != BLOOD_SHA256:
        os.remove(tgz)
        sys.exit(f"SHA-256 mismatch of {os.path.basename(tgz)}: got {h.hexdigest()}")
    tmp = dest + ".part"
    shutil.rmtree(tmp, ignore_errors=True)
    with tarfile.open(tgz) as t:
        t.extractall(tmp, filter="data")
    top = os.listdir(tmp)
    if "blood" not in top and len(top) == 1:
        tmp = os.path.join(tmp, top[0])
    os.replace(tmp, dest)
    return dest


def browser(cache):
    """The sources, exactly as in the pinned commit."""
    src = os.path.join(cache, "blood-browser")
    git = ["git", "-c", "core.hooksPath=/dev/null", "-c", "core.autocrlf=false", "-C", src]
    if not os.path.isdir(os.path.join(src, ".git")):
        os.makedirs(src, exist_ok=True)
        run(git + ["init", "-q"])
    have = subprocess.run(git + ["cat-file", "-e", BROWSER_COMMIT + "^{commit}"], stderr=subprocess.DEVNULL)
    if have.returncode:
        run(git + ["fetch", "-q", "--depth", "1", BROWSER_URL, BROWSER_COMMIT])
    run(git + ["checkout", "-q", "--force", BROWSER_COMMIT])
    run(git + ["clean", "-qfdx", "pkg"])
    shutil.copytree(os.path.join(ROOT, "lib", "web", "blood"), os.path.join(src, "pkg", "czweb"))
    # Not its built-in font (SIL OFL): lib/web/font.c makes one of the kernel's.
    with open(os.path.join(src, "pkg", "fonts", "fallback_data.blood"), "w") as f:
        f.write('namespace fonts\n\npriv const LAST_RESORT: [u8; 1] = b"\\x00"\n')
    for name, old, new in PATCHES:
        path = os.path.join(src, "pkg", *name.split("/"))
        with open(path, encoding="utf-8", newline="") as f:
            text = f.read()
        if text.count(old) != 1:
            sys.exit(f"{name}: the place to change is not there")
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write(text.replace(old, new))
    return src


def build(cache, target, out):
    tc, src = compiler(cache), browser(cache)
    clang = next((c for c in ("clang-18", "clang-19", "clang-20", "clang") if shutil.which(c)), None)
    if not clang:
        sys.exit("clang not found (18 or later)")
    home = os.path.join(cache, "home")
    os.makedirs(home, exist_ok=True)
    env = {"HOME": home, "PATH": f"{tc}:/usr/local/bin:/usr/bin:/bin", "BLOOD_CC": shutil.which(clang)}
    if target.startswith("aarch64"):
        env["BLOOD_CPU"] = "generic"       # Cortex-A53: nothing beyond Armv8.0
    os.makedirs(os.path.dirname(out), exist_ok=True)
    run([os.path.join(tc, "blood"), "pkg", "fetch"], cwd=src, env=env)       # checks package.lock
    run([os.path.join(tc, "blood"), "build", "czweb", "--emit", "staticlib", "--release", "--target", target,
         "--emit-header", out[:-2] + "_lib.h", "-o", out], cwd=src, env=env)
    return clang


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["build", "test"])
    ap.add_argument("--cache", default=os.path.join(ROOT, "tools", "cache", "web-engine"))
    ap.add_argument("-o", "--out", default=os.path.join(ROOT, "build", "web-engine"), help="output directory")
    a = ap.parse_args()
    if sys.platform != "linux" or os.uname().machine != "x86_64":
        sys.exit("needs Linux on x86-64 (on Windows: WSL)")
    cache, out = os.path.abspath(a.cache), os.path.abspath(a.out)
    os.makedirs(cache, exist_ok=True)
    if a.cmd == "build":
        lib = os.path.join(out, "czweb.a")
        build(cache, "aarch64-unknown-linux-musl", lib)
        objcopy = os.environ.get("CROSS", "aarch64-elf-") + "objcopy"
        run([objcopy] + [x for s in OURS for x in ("--redefine-sym", f"{s}=cz_web_{s}")] + [lib])
        print(f"OK {lib} ({os.path.getsize(lib) >> 20} MiB); link it with tools/build.py --web {os.path.relpath(lib)}")
        return
    d = os.path.join(out, "host")
    os.makedirs(d, exist_ok=True)
    clang = next((c for c in ("clang-18", "clang-19", "clang-20", "clang") if shutil.which(c)), "clang")
    for name, parts in (("cookies", ["cookies"]), ("cache", ["cache", "cookies"]), ("imports", ["imports"]), ("plain", ["plain"]), ("csp", ["csp"])):     # they need nothing of Blood, so they go first
        exe = os.path.join(d, name + "_test")
        run([clang, "-std=gnu11", "-g", "-O1", "-Wall", "-Wextra", "-Werror", "-D_GNU_SOURCE", "-DCZ_WEB", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
             "-I", os.path.join(ROOT, "include"), "-I", os.path.join(ROOT, "lib", "web"), os.path.join(ROOT, "tests", "host", "web", name + "_test.c")] +
            [os.path.join(ROOT, "lib", "web", p + ".c") for p in parts] + ["-o", exe])
        run([exe])
    lib = os.path.join(d, "czweb.a")
    clang = build(cache, "x86_64-unknown-linux-gnu", lib)
    here = os.path.join(ROOT, "tests", "host", "web")
    exe = os.path.join(d, "session_test")
    objs = []
    fonts = [f"gui/gfx/fonts/font_{n}.c" for n in ("6x8", "8x16", "misaki8", "spleen16", "ja12")]
    for c in ["lib/web/font.c", "gui/gfx/text.c", "lib/libc/utf8.c"] + fonts:
        objs.append(os.path.join(d, os.path.basename(c)[:-2] + ".o"))
        run([clang, "-std=gnu11", "-g", "-O1", "-Wall", "-ffunction-sections", "-fsanitize=undefined",
             "-fsanitize-trap=undefined", "-I", os.path.join(ROOT, "include"), "-c", os.path.join(ROOT, c), "-o", objs[-1]])
    # Of text.c only the search for a glyph is used; the rest would need the drawing code.
    run([clang, "-g", "-O1", "-Wall", "-Werror", "-I", d, os.path.join(here, "session_test.c")] + objs +
        [lib, "-Wl,--gc-sections", "-lm", "-lpthread", "-ldl", "-o", exe])
    looks = os.path.join(d, "display_test")
    run([clang, "-g", "-O1", "-Wall", "-Werror", "-I", d, os.path.join(here, "display_test.c")] + objs +
        [lib, "-Wl,--gc-sections"] + [f"-Wl,--wrap={f}" for f in ("malloc", "calloc", "realloc", "posix_memalign")] +
        ["-lm", "-lpthread", "-ldl", "-o", looks])
    run([exe, os.path.join(here, "site"), os.path.join(d, "")])
    run([looks, os.path.join(d, "")])


if __name__ == "__main__":
    main()
