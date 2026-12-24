"""User apps: the kernel's symbol table for them, and the .app builder.

Library of tools/build.py (kernel_exports) and tools/buildapp.py (build_app).
The package format is described in services/appmod/czapp.h: change both
together.  See docs/modules/appmod.md.
"""
import json
import os
import re
import struct
import subprocess
import zlib
from concurrent.futures import ThreadPoolExecutor

import build

ROOT = build.ROOT

# The API of user apps: every function (and extern variable) that these public
# headers declare and the kernel defines.  Headers of drivers (board, display,
# USB, SDIO, VCHIQ, ...) and of the emulator are left out on purpose.
API_HEADERS = ["cz/" + h for h in (
    "appmod.h audio_util.h crypto.h gfx.h gl.h hal.h heavy.h kernel.h keys.h mem.h music_codec.h "
    "music_player.h net.h pool.h port.h power_pm.h proc.h services.h shapo.h shell_keys.h soc.h ssh.h "
    "tailscale.h term_vt.h tgl.h tty.h types.h ui.h utf8.h v3d.h vfs.h video.h wifi_manager.h wireless.h").split()]
LIBC_DIR = "include/libc"

HDR = struct.Struct("<8s4Ii HcB 24s32s16s 15I 7I")
assert HDR.size == 192
MAGIC = b"CZAPP\r\n\x01"
ICON_SIZE = 32 * 32 * 2
MAX_CMDS = 8


class AppError(Exception):
    pass


def _run(cmd, what):
    r = build.sh(cmd)
    if r.returncode != 0:
        raise AppError(f"{what}:\n{r.stdout}")
    return r.stdout


def fnv1a(name):
    h = 0xcbf29ce484222325
    for c in name.encode():
        h = ((h ^ c) * 0x100000001b3) & (2 ** 64 - 1)
    return h


def write_if_changed(path, text):
    try:
        with open(path, encoding="utf-8") as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


# ------------------------------------------------------------------- kernel side
def api_names(incs, gen):
    """Names declared by the public headers (repo root is the working directory)."""
    libc = []
    for dp, dns, fns in os.walk(LIBC_DIR):
        dns.sort()
        libc += [os.path.relpath(os.path.join(dp, f), LIBC_DIR).replace(os.sep, "/")
                 for f in sorted(fns) if f.endswith(".h")]
    src, aux = os.path.join(gen, "api.c"), os.path.join(gen, "api.aux")
    write_if_changed(src, "".join(f"#include <{h}>\n" for h in libc + API_HEADERS))
    _run([build.CC] + build.BASE_CFLAGS + incs + ["-aux-info", aux, "-c", src, "-o", os.path.join(gen, "api.o")],
         "public headers")
    names = set()
    with open(aux, encoding="utf-8") as f:
        for ln in f:
            m = re.match(r"/\* (\S+?):\d+:\w+ \*/ extern (.*)", ln)
            if m and "include/" in m.group(1):
                f_ = re.search(r"(\w+) \(", m.group(2))
                if f_:
                    names.add(f_.group(1))
    for h in ["include/" + h for h in API_HEADERS] + [LIBC_DIR + "/" + h for h in libc]:
        with open(h, encoding="utf-8") as f:
            for ln in f:                                  # extern const char x[], *y;
                m = re.match(r'extern\s+(?!")([^(;]*);', ln)
                if m:
                    names.update(re.search(r"(\w+)\s*(\[[^\]]*\])*$", d.strip()).group(1)
                                 for d in m.group(1).split(","))
    return names


def kernel_exports(bdir, incs, libs):
    """Generate and assemble the table of symbols for user apps.  Returns the
    object file to link; also writes <bdir>/app_exports.txt for build_app()."""
    gen = os.path.join(bdir, "gen", "app_exports")
    os.makedirs(gen, exist_ok=True)
    defined = set()
    for ln in _run([build.NM, "-g", "--defined-only"] + libs, "nm").splitlines():
        p = ln.split()
        if len(p) == 3:
            defined.add(p[2])
    names = sorted(api_names(incs, gen) & defined, key=fnv1a)
    if len({fnv1a(n) for n in names}) != len(names):
        raise AppError("two exported symbols have the same hash: rename one")
    asm = ["/* made by tools/appsdk.py */", ".section .rodata.cz_app_exports, \"a\"", ".balign 8",
           ".global cz__app_exports, cz__app_exports_count",
           "cz__app_exports_count: .quad %d" % len(names), "cz__app_exports:"]
    asm += [f".quad 0x{fnv1a(n):016x}, {n}" for n in names]
    src, obj = os.path.join(gen, "table.S"), os.path.join(gen, "table.o")
    write_if_changed(src, "\n".join(asm) + "\n")
    if not os.path.exists(obj) or os.path.getmtime(obj) < os.path.getmtime(src):
        _run([build.CC] + build.BASE_ASFLAGS + ["-c", src, "-o", obj], "export table")
    write_if_changed(os.path.join(bdir, "app_exports.txt"), "\n".join(sorted(names)) + "\n")
    return obj


# ------------------------------------------------------------------- linked app -> package
class Elf:
    """Just enough of ELF64 little endian for the output of tools/app.ld."""

    def __init__(self, data):
        self.d = data
        if data[:6] != b"\x7fELF\2\1" or struct.unpack_from("<H", data, 18)[0] != 183:
            raise AppError("not an AArch64 ELF file")
        shoff, = struct.unpack_from("<Q", data, 40)
        n, stri = struct.unpack_from("<HH", data, 60)
        # name, type, flags, addr, offset, size, link, info, align, entsize
        self.sec = [struct.unpack_from("<IIQQQQIIQQ", data, shoff + 64 * i) for i in range(n)]
        self.names = [self.cstr(self.sec[stri][4] + s[0]) for s in self.sec]

    def cstr(self, off):
        return self.d[off:self.d.index(b"\0", off)].decode()

    def symbols(self, sh_type):
        for s in self.sec:
            if s[1] == sh_type:
                stro = self.sec[s[6]][4]
                out = []
                for o in range(s[4], s[4] + s[5], 24):
                    name, info, _, shndx, value, _ = struct.unpack_from("<IBBHQQ", self.d, o)
                    out.append((self.cstr(stro + name), info >> 4, shndx, value))
                return out
        return []

    def relocs(self):
        for s in self.sec:
            if s[1] == 4 and s[2] & 2:                    # SHT_RELA, allocated
                for o in range(s[4], s[4] + s[5], 24):
                    off, info, add = struct.unpack_from("<QQq", self.d, o)
                    yield off, info & 0xffffffff, info >> 32, add

    def image(self, size):
        img = bytearray(size)
        for s in self.sec:
            if s[1] == 1 and s[2] & 2 and s[5] and s[3] < size:   # SHT_PROGBITS, allocated
                if s[3] + s[5] > size:
                    raise AppError("section outside of the image")
                img[s[3]:s[3] + s[5]] = self.d[s[4]:s[4] + s[5]]
        return img


def cz_abi():
    with open(os.path.join(ROOT, "include/cz/appmod.h"), encoding="utf-8") as f:
        return int(re.search(r"#define CZ_APP_ABI (\d+)", f.read()).group(1))


def pack(elf_data, version, exports=None):
    """ELF -> (id, package bytes).  exports: names the kernel offers (None: do not check)."""
    elf = Elf(elf_data)
    sym = {n: v for n, _, shndx, v in elf.symbols(2) if shndx}
    img_size, mem_size = sym["__cz_img_end"], sym["__cz_mem_end"]
    img = elf.image(img_size)
    dyn = elf.symbols(11)
    rel, fix, imports, missing = {}, [], {}, []
    for off, typ, si, add in elf.relocs():
        if typ == 0:
            continue
        if typ not in (257, 1025, 1026, 1027):            # ABS64 GLOB_DAT JUMP_SLOT RELATIVE
            raise AppError(f"unsupported relocation type {typ} at 0x{off:x}")
        if off % 8 or off + 8 > img_size:
            raise AppError(f"relocation outside of the image or not aligned: 0x{off:x}")
        name, bind, shndx, value = dyn[si] if si else ("", 0, 1, 0)
        if shndx:                                         # in the app itself
            if not 0 <= value + add <= mem_size:
                raise AppError(f"pointer outside of the app at 0x{off:x}")
            rel[off] = value + add
        else:
            weak = bind == 2
            if exports is not None and name not in exports and not weak:
                missing.append(name)
            imports.setdefault(name, [len(imports), weak])
            imports[name][1] &= weak
            fix.append((off, imports[name][0], add))
    if missing:
        raise AppError("not in the kernel's app API: " + ", ".join(sorted(set(missing))) +
                       "\n(the API is what the headers listed in tools/appsdk.py declare)")

    def cstring(slot, what):
        if slot not in rel:
            raise AppError(f"{what} is missing")
        o = rel[slot]
        return bytes(img[o:img.index(b"\0", o)])

    strs = bytearray(b"\0")

    def add_str(b):
        at = len(strs)
        strs.extend(b + b"\0")
        return at

    a = sym["__cz_app_start"]
    if sym["__cz_app_end"] - a != 48:
        raise AppError("an app needs exactly one CZ_APP()")
    app_id, title = cstring(a, "CZ_APP id"), cstring(a + 8, ".title")
    glyph, color = bytes(img[a + 24:a + 25]), struct.unpack_from("<H", img, a + 26)[0]
    flags, order = struct.unpack_from("<Ii", img, a + 40)
    if a + 32 not in rel:
        raise AppError(".main is missing")
    if not re.fullmatch(rb"[a-z0-9_]{1,23}", app_id):
        raise AppError(f"app id {app_id.decode()!r}: use up to 23 of a-z 0-9 _")
    if not 1 <= len(title) <= 31 or len(version.encode()) > 15:
        raise AppError("title (1-31 bytes) or version (up to 15 bytes) too long")
    icon = bytes(img[rel[a + 16]:rel[a + 16] + ICON_SIZE]) if a + 16 in rel else b""
    cmds = []
    for c in range(sym["__cz_cmd_start"], sym["__cz_cmd_end"], 24):
        name = cstring(c, "command name")
        if len(name) > 23:
            raise AppError(f"command name too long: {name.decode()}")
        cmds.append(struct.pack("<4I", add_str(name), add_str(cstring(c + 8, "help text")), rel[c + 16], 0))
    if len(cmds) > MAX_CMDS:
        raise AppError(f"more than {MAX_CMDS} shell commands")
    imp = [struct.pack("<QII", fnv1a(n), add_str(n.encode()), weak) for n, (_, weak) in imports.items()]

    body = bytearray()

    def put(b):
        body.extend(bytes(-len(body) % 8))
        at = HDR.size + len(body)
        body.extend(b)
        return at

    # the parts a scan of the card reads come first
    icon_off = put(icon) if icon else 0
    cmd_off = put(b"".join(cmds))
    str_off = put(strs)
    imp_off = put(b"".join(imp))
    rel_off = put(b"".join(struct.pack("<II", *r) for r in sorted(rel.items())))
    fix_off = put(b"".join(struct.pack("<IIq", *f) for f in fix))
    img_off = put(img)

    def header(crc):
        return HDR.pack(MAGIC, cz_abi(), HDR.size + len(body), crc, flags, order, color, glyph, 0,
                        app_id, title, version.encode(), icon_off, img_off, img_size, mem_size,
                        rel_off, len(rel), imp_off, len(imp), fix_off, len(fix), cmd_off, len(cmds),
                        str_off, len(strs), rel[a + 32], *[0] * 7)

    return app_id.decode(), header(zlib.crc32(header(0) + body)) + bytes(body)


def package_id(data):
    """App id of a .app file, or None if it is not one."""
    if len(data) < HDR.size or data[:8] != MAGIC:
        return None
    return HDR.unpack_from(data)[8].split(b"\0")[0].decode("ascii", "replace")


# ------------------------------------------------------------------- building
def app_cflags(cfg, appdir, cxx=False):
    flags = [f for f in (build.BASE_CXXFLAGS if cxx else build.BASE_CFLAGS) if f not in ("-fno-pic", "-fno-pie")]
    flags += ["-fPIC", "-DCZ_USER_APP=1", "-Iinclude", "-Iinclude/libc", "-isystem", build.gcc_include(),
              "-I" + appdir]
    flags += ["-I" + os.path.normpath(os.path.join(appdir, p)) for p in cfg.get("include", [])]
    return flags + list(cfg.get("cflags", [])) + (list(cfg.get("cxxflags", [])) if cxx else [])


def build_app(appdir, bdir, jobs=4, outdir=None):
    """Build one app directory -> <outdir>/<id>.app (and .elf).  Returns (path, id,
    compiler warnings).  bdir is a kernel build: it says which symbols
    exist; outdir is <bdir>/apps unless given."""
    appdir = os.path.relpath(appdir, ROOT)
    outdir = outdir or os.path.join(bdir, "apps")
    try:
        with open(os.path.join(appdir, "app.json"), encoding="utf-8") as f:
            cfg = json.load(f)
        with open(os.path.join(bdir, "app_exports.txt"), encoding="utf-8") as f:
            exports = set(f.read().split())
    except (OSError, ValueError) as e:
        raise AppError(f"{e}" + ("\n(build the kernel first: tools/build.py -B %s)" % bdir
                                 if "app_exports" in str(e) else ""))
    srcs = [os.path.join(appdir, f) for f in sorted(os.listdir(appdir)) if f.endswith((".c", ".cpp", ".S"))]
    srcs += [os.path.normpath(os.path.join(appdir, s)) for s in cfg.get("sources", [])]
    objdir = os.path.join(outdir, "obj", os.path.basename(os.path.normpath(appdir)))
    os.makedirs(objdir, exist_ok=True)
    cflags, cxxflags = app_cflags(cfg, appdir), app_cflags(cfg, appdir, cxx=True)

    def compile_one(src):
        obj = os.path.join(objdir, os.path.basename(src) + ".o")
        cxx = src.endswith(".cpp")
        flags = (build.BASE_ASFLAGS + ["-Iinclude"]) if src.endswith(".S") else cxxflags if cxx else cflags
        cmd = [build.CXX if cxx else build.CC] + flags + ["-MMD", "-MP", "-MF", obj[:-2] + ".d", "-c", src, "-o", obj]
        if not build.needs_rebuild(obj, obj[:-2] + ".d", src, cmd):
            return obj, ""
        out = _run(cmd, src)
        with open(obj + ".cmd", "w") as f:
            f.write(build._cmd_sig(cmd))
        return obj, out

    with ThreadPoolExecutor(max_workers=max(1, jobs)) as ex:
        res = list(ex.map(compile_one, srcs))
    objs = [o for o, _ in res]
    if len(set(objs)) != len(objs):
        raise AppError("two sources have the same file name")
    ver = os.path.join(objdir, "local.ver")
    write_if_changed(ver, "{ local: *; };\n")
    tmp = os.path.join(objdir, "app.elf")
    warn = _run([build.LD, "-shared", "-Bsymbolic", "-z", "now", "-z", "max-page-size=4096", "--gc-sections",
                 "--no-warn-rwx-segments", "--fix-cortex-a53-835769", "--fix-cortex-a53-843419",
                 "--build-id=none", "--hash-style=sysv", "--version-script=" + ver, "-T", "tools/app.ld",
                 "-o", tmp] + objs + [build.libgcc()], "link")
    with open(tmp, "rb") as f:
        app_id, pkg = pack(f.read(), str(cfg.get("version", "0")), exports)
    out = os.path.join(outdir, app_id)
    os.replace(tmp, out + ".elf")
    with open(out + ".app", "wb") as f:
        f.write(pkg)
    return out + ".app", app_id, "".join(o for _, o in res) + warn


def user_apps():
    base = os.path.join(ROOT, "userapps")
    return [os.path.join("userapps", d) for d in sorted(os.listdir(base))
            if os.path.exists(os.path.join(base, d, "app.json"))] if os.path.isdir(base) else []
