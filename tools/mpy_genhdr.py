#!/usr/bin/env python3
"""Build-time generator for the MicroPython port (lib/python), run by tools/build.py.

MicroPython needs a few generated headers before it can be compiled:

  genhdr/mpversion.h            version / build date
  genhdr/qstrdefs.generated.h   every interned string (MP_QSTR_xxx) used by any source
  genhdr/moduledefs.h           built-in module table (MP_REGISTER_MODULE)
  genhdr/root_pointers.h        GC root pointers (MP_REGISTER_ROOT_POINTER)
  frozen_content.c              pure-Python modules frozen into the kernel (asyncio, ...)

Upstream makes them with make + py/makeqstrdefs.py & friends.  We do the same
steps here so the vendored tree in third_party/micropython stays untouched and
nothing from it is executed on the build host:

  * the list of core sources is read from py/py.mk (PY_CORE_O_BASENAME), so new
    core files of a MicroPython update are picked up automatically;
  * the static qstr tables are read from py/makeqstrdata.py with `ast`
    (data only, the script is never run);
  * the output formats follow py/makeqstrdata.py, py/makemoduledefs.py and
    py/make_root_pointers.py of the pinned release.  If an update changes one
    of them, the build of lib/python fails (and `python3 tools/micropython.py
    test` would catch subtle changes); adapt the matching function below.

Usage (build.py does this; see "generate" in lib/python/module.json):
  mpy_genhdr.py --module lib/python --out build/X/gen/lib_python --cc aarch64-elf-gcc \
      --port-sources FILE -- <cflags...>
Prints a JSON object {"sources": [...], "include": [...]} on the last line of stdout.
"""
import argparse
import ast
import datetime
import hashlib
import json
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MP = "third_party/micropython"


class GenError(Exception):
    pass


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def write_if_changed(path, text):
    """Write only when the content differs, so dependants are not rebuilt needlessly."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    try:
        if read(path) == text:
            return False
    except OSError:
        pass
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write(text)
    os.replace(tmp, path)
    return True


# --------------------------------------------------------------- source lists
def core_sources():
    """py/*.c of the core, from PY_CORE_O_BASENAME in py/py.mk."""
    mk = read(os.path.join(ROOT, MP, "py", "py.mk"))
    m = re.search(r"^PY_CORE_O_BASENAME\s*=\s*\$\(addprefix py/,\s*\\\n(.*?)^\s*\)", mk, re.M | re.S)
    if not m:
        raise GenError("py/py.mk: PY_CORE_O_BASENAME not found (upstream build files changed?)")
    names = re.findall(r"([A-Za-z0-9_]+)\.o", m.group(1))
    if len(names) < 50:
        raise GenError(f"py/py.mk: only {len(names)} core objects found")
    out = []
    for n in names:
        p = f"{MP}/py/{n}.c"
        if not os.path.exists(os.path.join(ROOT, p)):
            raise GenError(f"py/py.mk lists {n}.o but {p} does not exist")
        out.append(p)
    return out


# ------------------------------------------------------------ preprocessing
def qstr_cflags(cflags):
    """Flags for the qstr extraction pass: as for compiling, minus debug/dep/output options."""
    out, skip = [], False
    for f in cflags:
        if skip:
            skip = False
            continue
        if f in ("-MF", "-MT", "-MQ", "-o"):
            skip = True
            continue
        if f.startswith("-g") or f in ("-MMD", "-MD", "-MP", "-c"):
            continue
        out.append(f)
    return out + ["-DNO_QSTR"]


RE_LINE = re.compile(r'^#(?:line)?\s+\d+\s"([^"]+)"')
RE_QSTR = re.compile(r"MP_QSTR_[_a-zA-Z0-9]+")
RE_MODULE = re.compile(
    r"(?:MP_REGISTER_MODULE|MP_REGISTER_EXTENSIBLE_MODULE|MP_REGISTER_MODULE_DELEGATION)\(.*?,\s*.*?\);")
RE_ROOT = re.compile(r"MP_REGISTER_ROOT_POINTER\(.*?\);")
RE_COMPRESS = re.compile(r'MP_COMPRESSED_ROM_TEXT\("([^"]*)"\)')


def scan_preprocessed(text):
    """The equivalent of `makeqstrdefs.py split qstr|module|root_pointer` for one file.
    Like upstream, every line of the preprocessed output counts (also code that
    came from headers, e.g. inline functions); line markers are skipped."""
    qstrs, modules, roots = set(), set(), set()
    for line in text.splitlines():
        if "MP_" not in line or RE_LINE.match(line):
            continue
        for q in RE_QSTR.findall(line):
            qstrs.add(q[len("MP_QSTR_"):])
        modules.update(RE_MODULE.findall(line))
        roots.update(RE_ROOT.findall(line))
        if RE_COMPRESS.search(line):
            raise GenError("MP_COMPRESSED_ROM_TEXT found: keep MICROPY_ROM_TEXT_COMPRESSION off")
    return sorted(qstrs), sorted(modules), sorted(roots)


def _cache_name(src):
    return re.sub(r"[^A-Za-z0-9_.-]", "_", src) + ".json"


def _deps_from_makefile(path):
    try:
        txt = read(path).replace("\\\n", " ")
    except OSError:
        return []
    rhs = txt.split(":", 1)[1] if ":" in txt else ""
    return [d for d in rhs.split() if d]


def scan_source(cc, flags, flags_key, src, cache_dir):
    """Preprocess one source (cached on the source's dependencies) and scan it."""
    cache = os.path.join(cache_dir, _cache_name(src))
    try:
        with open(cache) as f:
            c = json.load(f)
        if c.get("flags") == flags_key:
            t = os.path.getmtime(cache)
            if all(os.path.exists(d) and os.path.getmtime(d) <= t for d in c["deps"]):
                return c["qstr"], c["module"], c["root"]
    except (OSError, ValueError, KeyError):
        pass
    depfile = cache + ".d"
    cmd = [cc, "-E"] + flags + ["-MD", "-MF", depfile, src]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                       encoding="utf-8", errors="replace", cwd=ROOT)
    if r.returncode != 0:
        raise GenError(f"preprocessing {src} failed:\n{r.stderr}")
    q, mo, ro = scan_preprocessed(r.stdout)
    deps = sorted(set([src] + _deps_from_makefile(depfile)))
    try:
        os.remove(depfile)
    except OSError:
        pass
    tmp = cache + ".tmp"
    with open(tmp, "w") as f:
        json.dump({"flags": flags_key, "deps": deps, "qstr": q, "module": mo, "root": ro}, f)
    os.replace(tmp, cache)
    return q, mo, ro


# ------------------------------------------------------------- qstr tables
def upstream_qstr_tables():
    """static_qstr_list, unsorted_qstr_list and codepoint2name from py/makeqstrdata.py,
    read as data (ast); the script is not executed."""
    path = os.path.join(ROOT, MP, "py", "makeqstrdata.py")
    tree = ast.parse(read(path), path)
    found = {}
    cp2name_extra = {}
    for node in tree.body:
        if not isinstance(node, ast.Assign) or len(node.targets) != 1:
            continue
        t = node.targets[0]
        if isinstance(t, ast.Name) and t.id in ("static_qstr_list", "unsorted_qstr_list", "codepoint2name"):
            found[t.id] = ast.literal_eval(node.value)
        elif (isinstance(t, ast.Subscript) and isinstance(t.value, ast.Name)
              and t.value.id == "codepoint2name"):
            # codepoint2name[ord("-")] = "hyphen"
            s = t.slice
            if (isinstance(s, ast.Call) and isinstance(s.func, ast.Name) and s.func.id == "ord"
                    and len(s.args) == 1 and isinstance(s.args[0], ast.Constant)):
                cp2name_extra[ord(s.args[0].value)] = ast.literal_eval(node.value)
            else:
                raise GenError("py/makeqstrdata.py: unexpected codepoint2name assignment")
    for k in ("static_qstr_list", "unsorted_qstr_list", "codepoint2name"):
        if k not in found:
            raise GenError(f"py/makeqstrdata.py: {k} not found (upstream generator changed)")
    cp2name = dict(found["codepoint2name"])
    cp2name.update(cp2name_extra)
    # Guard against a change of the hash / escape rules we replicate below.
    src = read(path)
    for needle in ("hash = 5381", "hash = (hash * 33) ^ b", "(1 << (8 * (bytes_hash or 2))) - 1",
                   'r"^[a-zA-Z0-9_]$"', '"_" + name + "_"', '"0x%02x" % c',
                   'QDEF0(MP_QSTRnull, 0, 0, "")'):
        if needle not in src:
            raise GenError(f"py/makeqstrdata.py changed ({needle!r} not found): "
                           "update make_qstrdefs() in tools/mpy_genhdr.py")
    return list(found["static_qstr_list"]), set(found["unsorted_qstr_list"]), cp2name


RE_NO_ESCAPE = re.compile(r"^[a-zA-Z0-9_]$")


def qstr_escape(qst, cp2name):
    def esc(c):
        if RE_NO_ESCAPE.match(c):
            return c
        name = cp2name.get(ord(c), "0x%02x" % ord(c))
        return "_" + name + "_"
    return "".join(map(esc, qst))


def compute_hash(qbytes, bytes_hash):
    h = 5381
    for b in qbytes:
        h = (h * 33) ^ b
    return (h & ((1 << (8 * (bytes_hash or 2))) - 1)) or 1


def make_qstrdefs(preprocessed):
    """py/makeqstrdata.py: preprocessed qstrdefs -> qstrdefs.generated.h"""
    static, unsorted, cp2name = upstream_qstr_tables()
    static_ident = set(qstr_escape(q, cp2name) for q in static)
    qcfgs, qstrs = {}, {}
    for line in preprocessed.splitlines():
        line = line.strip()
        m = re.match(r"^QCFG\((.+), (.+)\)", line)
        if m:
            v = m.group(2)
            if v[0] == "(" and v[-1] == ")":
                v = v[1:-1]
            qcfgs[m.group(1)] = v
            continue
        m = re.match(r"^Q\((.*)\)$", line)
        if not m:
            continue
        q = m.group(1)
        if q == "\\n":
            q = "\n"
        elif q == "\\r\\n":
            q = "\r\n"
        ident = qstr_escape(q, cp2name)
        if ident in static_ident or ident in qstrs:
            continue
        qstrs[ident] = (ident, q)
    if not qcfgs:
        raise GenError("empty qstr preprocessor output")
    blen = int(qcfgs["BYTES_IN_LEN"])
    bhash = int(qcfgs["BYTES_IN_HASH"])

    def make_bytes(q):
        qb = q.encode("utf8")
        if len(qb) >= (1 << (8 * blen)):
            raise GenError(f"qstr is too long: {q!r}")
        if all(32 <= ord(c) <= 126 and c != "\\" and c != '"' for c in q):
            data = q
        else:
            data = "".join("\\x%02x" % b for b in qb)
        return '%d, %d, "%s"' % (compute_hash(qb, bhash), len(qb), data)

    out = ["// This file was automatically generated by tools/mpy_genhdr.py (as py/makeqstrdata.py)", "",
           'QDEF0(MP_QSTRnull, 0, 0, "")']
    for q in static:
        out.append("QDEF0(MP_QSTR_%s, %s)" % (qstr_escape(q, cp2name), make_bytes(q)))
    for ident, q in sorted(qstrs.values(), key=lambda x: x[1]):
        out.append("QDEF%d(MP_QSTR_%s, %s)" % (0 if q in unsorted else 1, ident, make_bytes(q)))
    return "\n".join(out) + "\n"


def preprocess_qstrdefs(cc, cflags, collected, extra_defs):
    """cat py/qstrdefs.h <port qstrdefs> collected | sed 's/^Q(.*)/"&"/' | cpp | sed back"""
    parts = [read(os.path.join(ROOT, MP, "py", "qstrdefs.h"))]
    for p in extra_defs:
        parts.append(read(os.path.join(ROOT, p)))
    parts.append("\n".join(collected) + "\n")
    text = "\n".join(parts)
    text = re.sub(r"^Q\(.*\)", lambda m: '"' + m.group(0) + '"', text, flags=re.M)
    flags = [f for f in cflags if not f.startswith("-g") and f not in ("-c",)]
    r = subprocess.run([cc, "-E"] + flags + ["-x", "c", "-"], input=text, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, text=True, cwd=ROOT)
    if r.returncode != 0:
        raise GenError("preprocessing qstrdefs failed:\n" + r.stderr)
    return re.sub(r'^"(Q\(.*\))"', r"\1", r.stdout, flags=re.M)


# ----------------------------------------------------- module / root tables
def make_moduledefs(regs):
    """py/makemoduledefs.py"""
    reg_pat = re.compile(r"\s*(MP_REGISTER_MODULE|MP_REGISTER_EXTENSIBLE_MODULE)\(MP_QSTR_(.*?),\s*(.*?)\);",
                         re.S)
    del_pat = re.compile(r"\s*(?:MP_REGISTER_MODULE_DELEGATION)\((.*?),\s*(.*?)\);", re.S)
    text = "\n".join(regs)
    modules = sorted(set(reg_pat.findall(text)))
    delegations = sorted(set(del_pat.findall(text)))
    out = ["// Automatically generated by tools/mpy_genhdr.py (as py/makemoduledefs.py).", ""]
    mod_defs, ext_defs = set(), set()
    for macro, name, obj in modules:
        d = "MODULE_DEF_{}".format(name.upper())
        (mod_defs if macro == "MP_REGISTER_MODULE" else ext_defs).add(d)
        if "," in obj:
            raise GenError(f"{macro}({name}, {obj}): one object only")
        out.append("extern const struct _mp_obj_module_t {o};\n#undef {d}\n"
                   "#define {d} {{ MP_ROM_QSTR(MP_QSTR_{n}), MP_ROM_PTR(&{o}) }},\n".format(o=obj, d=d, n=name))
    if not mod_defs:
        raise GenError("no MP_REGISTER_MODULE found")
    out.append("\n#define MICROPY_REGISTERED_MODULES \\")
    for d in sorted(mod_defs):
        out.append("    {} \\".format(d))
    out.append("// MICROPY_REGISTERED_MODULES")
    out.append("\n#define MICROPY_HAVE_REGISTERED_EXTENSIBLE_MODULES  {}".format(len(ext_defs)))
    if ext_defs:
        out.append("\n#define MICROPY_REGISTERED_EXTENSIBLE_MODULES \\")
        for d in sorted(ext_defs):
            out.append("    {} \\".format(d))
        out.append("// MICROPY_REGISTERED_EXTENSIBLE_MODULES")
    if delegations:
        out.append("")
        for obj, fn in delegations:
            out.append("extern void {}(mp_obj_t self_in, qstr attr, mp_obj_t *dest);".format(fn))
        out.append("#define MICROPY_MODULE_DELEGATIONS \\")
        for obj, fn in delegations:
            out.append("    {{ MP_ROM_PTR(&{}), {} }}, \\".format(obj, fn))
        out.append("// MICROPY_MODULE_DELEGATIONS")
    return "\n".join(out) + "\n"


def make_root_pointers(regs):
    """py/make_root_pointers.py"""
    pat = re.compile(r"MP_REGISTER_ROOT_POINTER\((.*?)\);")
    items = sorted(set(pat.findall("\n".join(regs))))
    out = ["// Automatically generated by tools/mpy_genhdr.py (as py/make_root_pointers.py).", ""]
    out += [i + ";" for i in items]
    return "\n".join(out) + "\n"


def make_version(pin):
    tag = pin["version"]
    h = pin.get("commit", "")[:10] or "<no hash>"
    date = datetime.date.today()
    if "SOURCE_DATE_EPOCH" in os.environ:
        date = datetime.datetime.fromtimestamp(int(os.environ["SOURCE_DATE_EPOCH"]),
                                               datetime.timezone.utc).date()
    return ("// This file was generated by tools/mpy_genhdr.py (as py/makeversionhdr.py)\n"
            f'#define MICROPY_GIT_TAG "{tag}"\n#define MICROPY_GIT_HASH "{h}"\n'
            f'#define MICROPY_BUILD_DATE "{date.strftime("%Y-%m-%d")}"\n')


# ----------------------------------------------------------------- frozen
def c_string_literal(data):
    out, line = [], '"'
    for b in data:
        if b == 0x0a:
            ch = "\\n"
        elif b == 0x09:
            ch = "\\t"
        elif b == 0x22:
            ch = '\\"'
        elif b == 0x5c:
            ch = "\\\\"
        elif 32 <= b < 127 and b != 0x3f:      # '?' escaped: no trigraphs
            ch = chr(b)
        else:
            ch = "\\%03o" % b
        line += ch
        if ch == "\\n" or len(line) > 100:
            out.append(line + '"')
            line = '"'
    if line != '"':
        out.append(line + '"')
    return "\n    ".join(out) if out else '""'


def make_frozen(entries):
    """Frozen *source* modules (MICROPY_MODULE_FROZEN_STR): py/frozenmod.c reads
    mp_frozen_names ("a.py\\0b/c.py\\0\\0"), mp_frozen_str_sizes ({..., 0}) and
    mp_frozen_str_content ("<a>\\0<b>\\0")."""
    names = "".join(n + "\\0" for n, _ in entries) + "\\0"
    out = ["// Frozen Python modules, generated by tools/mpy_genhdr.py",
           '#include "py/bc.h"', "",
           "// No frozen .mpy modules.  The port still enables MICROPY_MODULE_FROZEN_MPY:",
           "// py/frozenmod.c only counts the str entries when both kinds are enabled.",
           "const mp_frozen_module_t *const mp_frozen_mpy_content[] = { NULL };", "",
           f'const char mp_frozen_names[] = "{names}";',
           "const uint32_t mp_frozen_str_sizes[] = { " + ", ".join(str(len(d)) for _, d in entries) + ", 0 };",
           "const char mp_frozen_str_content[] ="]
    for n, d in entries:
        out.append(f"    // {n}")
        out.append("    " + c_string_literal(d) + ' "\\0"')
    if not entries:
        out.append('    ""')
    out[-1] += ";"
    return "\n".join(out) + "\n"


def frozen_entries(spec):
    """spec: [{"dir": "<repo dir>", "prefix": "asyncio/", "files": [...] or "*.py"}]"""
    entries = []
    for e in spec:
        base = os.path.join(ROOT, e["dir"])
        files = e.get("files")
        if files in (None, "*.py"):
            if not os.path.isdir(base):     # an optional folder: git keeps no empty ones,
                continue                    # so a fresh clone may not have it
            files = sorted(f for f in os.listdir(base) if f.endswith(".py"))
        for fn in files:
            with open(os.path.join(base, fn), "rb") as f:
                entries.append((e.get("prefix", "") + fn, f.read()))
    return entries


# ------------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--module", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--cc", required=True)
    ap.add_argument("--port-sources", required=True, help="file: the module's own sources, one per line")
    ap.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("cflags", nargs=argparse.REMAINDER)
    a = ap.parse_args()
    cflags = a.cflags[1:] if a.cflags[:1] == ["--"] else a.cflags
    os.chdir(ROOT)

    with open(os.path.join(ROOT, a.module, "module.json")) as f:
        cfg = json.load(f).get("micropython", {})
    with open(os.path.join(ROOT, MP, "CARDPUTER.json")) as f:
        pin = json.load(f)
    with open(a.port_sources) as f:
        port = [l.strip() for l in f if l.strip()]

    out = a.out
    genhdr = os.path.join(out, "genhdr")
    os.makedirs(genhdr, exist_ok=True)
    gen_c = []

    # 1. version header (needed by the qstr pass)
    write_if_changed(os.path.join(genhdr, "mpversion.h"), make_version(pin))

    # 2. frozen modules (a generated .c compiled with the module)
    frozen = frozen_entries(cfg.get("frozen", []))
    if frozen:
        p = os.path.join(out, "frozen_content.c")
        write_if_changed(p, make_frozen(frozen))
        gen_c.append(os.path.relpath(p, ROOT))

    # 3. sources: core (from py.mk) + selected upstream files + the port
    srcs = core_sources() + [f"{MP}/{s}" for s in cfg.get("sources", [])]
    for s in srcs:
        if not os.path.exists(os.path.join(ROOT, s)):
            raise GenError(f"{s} not found (module.json micropython.sources)")
    scan = [s for s in srcs if not re.search(r"/py/nlr[^/]*\.c$", s)] + port   # SRC_QSTR_IGNORE = py/nlr%

    # 4. qstr / module / root pointer extraction
    flags = qstr_cflags(cflags)
    flags_key = hashlib.sha256("\0".join(flags).encode()).hexdigest()
    cache_dir = os.path.join(out, "scan")
    os.makedirs(cache_dir, exist_ok=True)
    qstrs, mods, roots = set(), set(), set()
    with ThreadPoolExecutor(max_workers=a.jobs) as ex:
        for q, mo, ro in ex.map(lambda s: scan_source(a.cc, flags, flags_key, s, cache_dir), scan):
            qstrs.update(q)
            mods.update(mo)
            roots.update(ro)
    collected = sorted("Q(" + q + ")" for q in qstrs)
    pre = preprocess_qstrdefs(a.cc, cflags, collected, cfg.get("qstrdefs", []))
    changed = [n for n, t in (("qstrdefs.generated.h", make_qstrdefs(pre)),
                              ("moduledefs.h", make_moduledefs(sorted(mods))),
                              ("root_pointers.h", make_root_pointers(sorted(roots))))
               if write_if_changed(os.path.join(genhdr, n), t)]
    if changed:
        print(f"mpy_genhdr: updated {', '.join(changed)} ({len(qstrs)} qstrs, {len(mods)} modules)")
    print(json.dumps({"sources": srcs + gen_c, "include": [os.path.relpath(out, ROOT)]}))
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except GenError as e:
        print(f"mpy_genhdr: error: {e}")
        sys.exit(1)
