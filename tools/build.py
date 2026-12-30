#!/usr/bin/env python3
"""CardputerOS build driver (stdlib only).

Why not plain make: many people (and agents) work on different modules at the
same time.  A module that does not compile must not stop everybody else from
linking and booting.  So this driver:

  * discovers modules: every directory holding a `module.json` file
    (nested modules are allowed; a parent module never compiles the files of a
    nested module),
  * compiles each module's .c/.cpp/.S files into build/<variant>/obj/...
    (.cpp with $(CROSS)g++: -std=c++17 freestanding against include/cpp,
    see BASE_CXXFLAGS),
  * archives every module that compiled cleanly into lib<module>.a,
  * links all archives with --whole-archive (so initcall/app/shell-command
    sections are kept and strong symbols override the weak stubs in
    kernel/stubs).  A module that fails keeps its previous archive (if any)
    and the failure is reported; --strict stops there instead (no link, and
    the old kernel8.img is removed) and exits 1.

module.json (all keys optional):
  {
    "cflags":  ["-DFOO=1"],          extra flags for this module only (C, C++, .S)
    "cxxflags": ["-Wno-x"],          extra flags for this module's .cpp files only
    "include": ["third_party/lwip/src/include"],  extra -I (repo relative)
    "exclude": ["host/*", "*_test.c"],            fnmatch on module-relative path
    "sources": ["a.c", "b.S"],        explicit list instead of auto discovery
    "public_include": ["src/include"] added to -I of EVERY module
    "disabled": false,
    "generate": "tools/gen.py"        build-time generator, run before the
                                      module compiles (see run_generator())
    "elfapp": true                    an ELF app for /sd/apps (services/elf), not part
                                      of the kernel: compiled -fPIC, linked -shared into
                                      build/<v>/elfapps/<dir name>.elf (a string: that name)
    "userlib": "libcz", "uses": [..]  the library of ELF apps, see below
  }

libcz (lib/libcz, "userlib": "libcz"): the library of ELF apps, which run at EL0
(docs/modules/elf.md).  It is linked from its own sources plus those of other
modules ("uses"), compiled a second time with -fPIC and -DCZ_USER_LIB into
build/<v>/uobj/, and the result (build/<v>/libcz.so) is embedded in the kernel.
  "uses": [{"module": "gui/gfx", "only": [...], "exclude": [...], "archive": true}]
only / exclude: fnmatch on the module-relative path; archive: take only what the
rest refers to.  It exports its cz_*, ak_*, gl* and cJSON_* functions and the C library; the
names are in build/<v>/exports.txt.  An ELF app that needs a symbol missing
from it fails its module.

"generate": the script is run as
    python3 SCRIPT --module DIR --out build/<v>/gen/<module> --cc CC
                   --port-sources FILE -j N -- <the module's cflags>
(--port-sources lists the module's own sources, one per line).  It writes
headers / sources under --out (only when their content changes, so nothing is
rebuilt needlessly) and prints, as the LAST line of stdout, a JSON object
{"sources": [extra source files, absolute or repo relative],
 "include": [extra -I directories]}.  A non-zero exit fails the module.
lib/python uses it for MicroPython's generated headers (tools/mpy_genhdr.py).

Usage:
  python3 tools/build.py                 # build default variant (build/default)
  python3 tools/build.py -B build/me     # private build dir (use one per agent!)
  python3 tools/build.py --only kernel/core,drivers/soc
  python3 tools/build.py --strict        # fail if any module fails
  python3 tools/build.py --list          # list modules
  python3 tools/build.py clean
"""
import argparse
import fnmatch
import json
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SEARCH_ROOTS = ["kernel", "lib", "drivers", "fs", "net", "gui", "services", "apps", "third_party", "sdk"]
SKIP_DIR_NAMES = {"host", "tests", ".git", "build"}

CROSS = os.environ.get("CROSS", "aarch64-elf-")
CC = CROSS + "gcc"
CXX = os.environ.get("CXX", CROSS + "g++")
AR = CROSS + "ar"
LD = CROSS + "ld"
OBJCOPY = CROSS + "objcopy"
SIZE = CROSS + "size"
NM = CROSS + "nm"

# Cortex-A53 errata 835769 / 843419: compiler and linker workarounds (as Linux).
ARCH_FLAGS = ["-mcpu=cortex-a53+nocrypto", "-mabi=lp64",
              "-mfix-cortex-a53-835769", "-mfix-cortex-a53-843419"]
BASE_CFLAGS = ARCH_FLAGS + [
    "-O2", "-g", "-std=gnu11",
    "-ffreestanding", "-nostdinc", "-fno-stack-protector", "-fno-common",
    "-fno-pic", "-fno-pie", "-ffunction-sections", "-fdata-sections",
    "-fno-omit-frame-pointer",
    "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-sign-compare",
    "-Wno-missing-field-initializers", "-Werror=implicit-function-declaration",
    "-Werror=return-type", "-Werror=incompatible-pointer-types",
    "-D__CARDPUTER_OS__=1",
]
BASE_ASFLAGS = ARCH_FLAGS + ["-g", "-D__ASSEMBLY__", "-D__CARDPUTER_OS__=1"]
# ELF apps (module.json "elfapp"): position independent, only the descriptor visible
APP_CFLAGS = [f for f in BASE_CFLAGS if f not in ("-fno-pic", "-fno-pie")] + ["-fPIC", "-fvisibility=hidden"]
APP_LDFLAGS = ["-shared", "-nostdlib", "-Wl,-z,text", "-Wl,-z,max-page-size=4096", "-Wl,--hash-style=sysv",
               "-Wl,-z,noexecstack", "-Wl,--build-id=none"]
# libcz: the same, without hiding (a version script picks what it exports)
ULIB_CFLAGS = [f for f in APP_CFLAGS if f != "-fvisibility=hidden"]

# C++17 modules: the same freestanding core as BASE_CFLAGS but g++ with
# -std=c++17 and no exceptions/RTTI/static-initialization overhead; no
# libstdc++ runtime is linked (kernel/hal/cpprt.cpp provides what little the
# code can reference).  Standard headers come from include/cpp, which is only
# searched for .cpp compiles, so C modules stay byte-for-byte unchanged.
BASE_CXXFLAGS = [
    "-mcpu=cortex-a53+nocrypto", "-mabi=lp64",
    "-mfix-cortex-a53-835769", "-mfix-cortex-a53-843419",
    "-O2", "-g", "-std=c++17",
    "-ffreestanding", "-nostdinc", "-fno-stack-protector", "-fno-common",
    "-fno-pic", "-fno-pie", "-ffunction-sections", "-fdata-sections",
    "-fno-omit-frame-pointer",
    "-fno-exceptions", "-fno-rtti", "-fno-threadsafe-statics",
    "-fno-use-cxa-atexit",
    "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-sign-compare",
    "-Wno-missing-field-initializers",
    "-Werror=return-type",
    "-D__CARDPUTER_OS__=1",
    "-Iinclude/cpp",
]

APP_CXXFLAGS = [f for f in BASE_CXXFLAGS if f not in ("-fno-pic", "-fno-pie")] + ["-fPIC", "-fvisibility=hidden"]
ULIB_CXXFLAGS = [f for f in APP_CXXFLAGS if f != "-fvisibility=hidden"]


def sh(cmd, **kw):
    # errors="replace": a compiler message may quote bytes that are not UTF-8
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", **kw)


def gcc_include():
    r = sh([CC, "-print-file-name=include"])
    return r.stdout.strip()


def libgcc():
    return sh([CC, "-print-libgcc-file-name"]).stdout.strip()


class Module:
    def __init__(self, rel):
        self.rel = rel  # repo-relative dir
        self.name = rel.replace("/", "_")
        path = os.path.join(ROOT, rel, "module.json")
        try:
            with open(path) as f:
                txt = f.read().strip()
            self.cfg = json.loads(txt) if txt else {}
        except Exception as e:  # broken module.json -> module fails
            self.cfg = {}
            self.cfg_error = f"{path}: {e}"
        else:
            self.cfg_error = None
        self.sources = []
        self.failed = False
        self.errors = []


def discover_modules():
    mods = []
    for top in SEARCH_ROOTS:
        base = os.path.join(ROOT, top)
        if not os.path.isdir(base):
            continue
        for dirpath, dirnames, filenames in os.walk(base):
            dirnames[:] = sorted(d for d in dirnames if d not in SKIP_DIR_NAMES and not d.startswith("."))
            if "module.json" in filenames:
                mods.append(Module(os.path.relpath(dirpath, ROOT)))
    mod_dirs = {m.rel for m in mods}
    for m in mods:
        if m.cfg.get("sources"):
            m.sources = [os.path.normpath(os.path.join(m.rel, s)) for s in m.cfg["sources"]]
            continue
        excl = m.cfg.get("exclude", [])
        srcs = []
        base = os.path.join(ROOT, m.rel)
        for dirpath, dirnames, filenames in os.walk(base):
            relp = os.path.relpath(dirpath, ROOT)
            keep = []
            for d in sorted(dirnames):
                sub = os.path.normpath(os.path.join(relp, d))
                if d in SKIP_DIR_NAMES or d.startswith(".") or sub in mod_dirs:
                    continue
                keep.append(d)
            dirnames[:] = keep
            for fn in sorted(filenames):
                if not (fn.endswith(".c") or fn.endswith(".cpp") or fn.endswith(".S")):
                    continue
                full = os.path.normpath(os.path.join(relp, fn))
                modrel = os.path.relpath(full, m.rel)
                if any(fnmatch.fnmatch(modrel, p) for p in excl):
                    continue
                srcs.append(full)
        m.sources = srcs
    return mods


def run_generator(m, bdir, args, cflags, minc):
    """module.json "generate": "tools/x.py" runs before the module is compiled.
    The script gets the module's own sources and the compile flags, writes
    whatever it generates under build/<variant>/gen/<module>/ and prints, as
    the last line of its output, {"sources": [...], "include": [...]}: extra
    sources to compile into the module (repo relative, e.g. vendored upstream
    files or generated .c) and extra include dirs.  Used by lib/python
    (MicroPython: tools/mpy_genhdr.py).  Returns False if it failed."""
    gout = os.path.join(bdir, "gen", m.name)
    os.makedirs(gout, exist_ok=True)
    lst = os.path.join(gout, "port-sources.txt")
    with open(lst, "w") as f:
        f.write("\n".join(m.sources) + "\n")
    gflags = cflags + ["-I" + gout]
    cmd = [sys.executable, m.cfg["generate"], "--module", m.rel, "--out", gout, "--cc", CC,
           "--port-sources", lst, "-j", str(args.jobs), "--"] + gflags
    r = sh(cmd)
    lines = r.stdout.strip().splitlines()
    info = None
    if r.returncode == 0 and lines:
        try:
            info = json.loads(lines[-1])
        except ValueError:
            info = None
    if info is None:
        m.failed = True
        m.errors.append(f"generator {m.cfg['generate']} failed (exit {r.returncode}):\n{r.stdout}")
        return False
    if len(lines) > 1:
        print("\n".join(lines[:-1]))
    own = set(m.sources)
    m.sources = m.sources + [os.path.normpath(s) for s in info.get("sources", []) if s not in own]
    minc.extend("-I" + os.path.normpath(p) for p in info.get("include", []))
    # one archive per module: object basenames must be unique or `ar r` drops members
    seen = {}
    for s in m.sources:
        b = os.path.basename(s)
        if b in seen:
            m.failed = True
            m.errors.append(f"{m.rel}: two sources named {b}: {seen[b]} and {s}")
            return False
        seen[b] = s
    return True


def _cmd_sig(cmd):
    return " ".join(cmd) + "\n"


def needs_rebuild(obj, dep, src, cmd=None):
    if not os.path.exists(obj) or not os.path.exists(dep):
        return True
    if cmd is not None:
        # rebuild when the command line changed (e.g. a different -D set)
        try:
            with open(obj + ".cmd") as f:
                if f.read() != _cmd_sig(cmd):
                    return True
        except OSError:
            return True
    ot = os.path.getmtime(obj)
    if os.path.getmtime(src) > ot:
        return True
    try:
        with open(dep) as f:
            txt = f.read().replace("\\\n", " ")
    except OSError:
        return True
    parts = txt.split(":", 1)
    if len(parts) < 2:
        return True
    for line in txt.splitlines():
        if ":" not in line:
            continue
        rhs = line.split(":", 1)[1]
        for d in rhs.split():
            if d and os.path.exists(d) and os.path.getmtime(d) > ot:
                return True
            if d and not os.path.exists(d) and not d.endswith(":"):
                return True
        break  # only the first rule lists real prerequisites
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("action", nargs="?", default="build", choices=["build", "clean", "list"])
    ap.add_argument("-B", "--build-dir", default=os.environ.get("CZ_BUILD", "build/default"))
    ap.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--only", default="", help="comma separated module dirs to (re)compile; others reuse archives")
    ap.add_argument("--skip", default="", help="comma separated module dirs to leave out of the link")
    ap.add_argument("--strict", action="store_true")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("-v", "--verbose", action="store_true")
    ap.add_argument("-D", action="append", default=[], help="extra -D for all modules")
    ap.add_argument("--oxide", action="store_true", help="enable tsgo + esbuild + Oxide")
    ap.add_argument("--web", metavar="LIB", help="with the Web app (lib/web); LIB from tools/web_engine.py")
    ap.add_argument("--oxide-el0", action="store_true",
                    help="link the isolated JavaScript evaluator into libcz for ELF apps")
    args = ap.parse_args()
    if args.oxide_el0:
        args.strict = True
    if args.web:
        args.web = os.path.abspath(args.web)
        if os.path.basename(args.web) != "czweb.a":
            ap.error("--web: the library must be called czweb.a (linker.ld finds its sections by that name)")
        args.D.append("CZ_WEB")
    js = {"CZ_NODE", "CZ_TYPESCRIPT"}
    if "CZ_RIG_JS" in args.D:
        if "CZ_ZCLAW" not in args.D or "CZ_RIG_AUTO" in args.D:
            ap.error("CZ_RIG_JS requires CZ_ZCLAW and cannot be combined with CZ_RIG_AUTO")
        for flag in ("CZ_OXIDE_WORKERS", "CZ_RIG_SHARED"):
            if flag not in args.D:
                args.D.append(flag)
    if 'CZ_ZCLAW' in args.D or 'CZ_OXIDE_WORKERS' in args.D or any(d.split("=")[0] in js for d in args.D):
        args.oxide = True
        args.D = [d for d in args.D if d.split("=")[0] not in js]
    if "CZ_ZCLAW" in args.D and not {"CZ_ZCODE","CZ_CZGITFS"}.issubset(args.D):
        ap.error("CZ_ZCLAW requires CZ_ZCODE and CZ_CZGITFS")
    if "CZ_POOL_RESIDENT" not in args.D:
        args.D.append("CZ_POOL_RESIDENT")      # long computations on the other cores (kernel/core/resident.c, away.c)
    if args.oxide:
        args.strict = True
        args.D.extend(["CZ_SELFTEST_TAMAGO", "CZ_SELFTEST_ESBUILD",
                       "CZ_SELFTEST_TSGO", "CZ_SELFTEST_TSGO_CHECK", "CZ_OXIDE_CZC", "CZ_OXIDE_SHELL"])

    os.chdir(ROOT)
    bdir = args.build_dir
    if args.action == "clean":
        shutil.rmtree(bdir, ignore_errors=True)
        print(f"removed {bdir}")
        return 0

    mods = [m for m in discover_modules() if not m.cfg.get("disabled")]
    if args.action == "list" or args.list:
        for m in mods:
            print(f"{m.rel:40s} {len(m.sources):4d} files")
        return 0

    if (args.oxide or args.oxide_el0) and not all(
            os.path.isfile(f"third_party/quickjs-oxide/{part}/Cargo.toml")
            for part in ("core", "frontend", "regexp")):
        ap.error("missing QuickJS Oxide sources. Run git submodule update --init -- third_party/quickjs-oxide")

    skip = {s.strip().rstrip("/") for s in args.skip.split(",") if s.strip()}
    only = {s.strip().rstrip("/") for s in args.only.split(",") if s.strip()}
    mods = [m for m in mods if m.rel not in skip]

    incs = ["-Iinclude", "-Iinclude/libc", "-isystem", gcc_include()]
    for m in mods:
        for p in m.cfg.get("public_include", []):
            incs.append("-I" + os.path.normpath(os.path.join(m.rel, p)))
    # czgit is part of the system; -D CZ_CZGITFS changes where it keeps its files (/wt)
    if not any(d.split("=")[0] == "CZ_CZGIT" for d in args.D):
        args.D.append("CZ_CZGIT")
    extra_d = ["-D" + d for d in args.D]

    objdir = os.path.join(bdir, "obj")
    ulib = next((m for m in mods if m.cfg.get("userlib")), None)
    if args.oxide_el0 and not ulib:
        ap.error("--oxide-el0 requires libcz")
    libdir = os.path.join(bdir, "lib")
    os.makedirs(libdir, exist_ok=True)

    jobs = []
    for m in mods:
        if m.cfg_error:
            m.failed = True
            m.errors.append(m.cfg_error)
            continue
        if (only and m.rel not in only) or m is ulib:
            continue
        mflags = list(m.cfg.get("cflags", []))
        minc = ["-I" + os.path.normpath(p) for p in m.cfg.get("include", [])]
        if m.cfg.get("generate") and not run_generator(m, bdir, args, BASE_CFLAGS + incs + minc + mflags + extra_d, minc):
            continue
        for src in m.sources:
            obj = obj_path(objdir, m, src)
            dep = obj[:-2] + ".d"
            os.makedirs(os.path.dirname(obj), exist_ok=True)
            if src.endswith(".S"):
                compiler, flags = CC, BASE_ASFLAGS + incs + minc + mflags + extra_d
            elif src.endswith(".cpp"):
                xbase = APP_CXXFLAGS if m.cfg.get("elfapp") else BASE_CXXFLAGS
                compiler, flags = CXX, (xbase + incs + minc + mflags +
                                        list(m.cfg.get("cxxflags", [])) + extra_d)
            else:
                cbase = APP_CFLAGS if m.cfg.get("elfapp") else BASE_CFLAGS
                compiler, flags = CC, cbase + incs + minc + mflags + extra_d
            cmd = [compiler] + flags + ["-MMD", "-MP", "-MF", dep, "-c", src, "-o", obj]
            jobs.append((m, src, obj, dep, cmd))

    ulib_objs = []
    if ulib and (not only or ulib.rel in only):
        ulib_objs = userlib_jobs(ulib, mods, bdir, incs, extra_d, jobs)

    def run(job):
        m, src, obj, dep, cmd = job
        if not needs_rebuild(obj, dep, src, cmd):
            return (job, None, False)
        if args.verbose:
            print(" ".join(cmd))
        r = sh(cmd)
        if r.returncode != 0:
            try:
                os.remove(obj)
            except OSError:
                pass
            return (job, r.stdout, True)
        try:
            with open(obj + ".cmd", "w") as f:
                f.write(_cmd_sig(cmd))
        except OSError:
            pass
        if r.stdout.strip():
            return (job, r.stdout, False)  # warnings
        return (job, "", False) if False else (job, None, False)

    compiled = 0
    with ThreadPoolExecutor(max_workers=args.jobs) as ex:
        for job, out, failed in ex.map(run, jobs):
            m = job[0]
            if failed:
                m.failed = True
                m.errors.append(out)
            elif out:
                sys.stdout.write(out)

    # archive modules
    linked = []
    failed_mods = []
    for m in mods:
        if m.cfg.get("elfapp") or m is ulib:
            if m.failed:
                failed_mods.append(m)
            continue                  # linked on its own
        lib = os.path.join(libdir, f"lib{m.name}.a")
        if m.failed:
            failed_mods.append(m)
            if os.path.exists(lib):
                linked.append(lib)
            continue
        if only and m.rel not in only:
            if os.path.exists(lib):
                linked.append(lib)
            continue
        objs = [os.path.join(objdir, s + ".o") for s in m.sources]
        if not objs:
            continue
        newest = max(os.path.getmtime(o) for o in objs)
        if not os.path.exists(lib) or os.path.getmtime(lib) < newest or _lib_members_changed(lib, objs):
            tmp = lib + ".tmp"
            if os.path.exists(tmp):
                os.remove(tmp)
            r = sh([AR, "rcsD", tmp] + objs)
            if r.returncode != 0:
                m.failed = True
                m.errors.append(r.stdout)
                failed_mods.append(m)
                if os.path.exists(lib):
                    linked.append(lib)
                continue
            os.replace(tmp, lib)
            _write_members(lib, objs)
            compiled += 1
        linked.append(lib)

    ulib_obj, exported = None, set()
    if ulib:
        if ulib_objs and not ulib.failed:
            msg = link_userlib(ulib_objs, bdir, args.oxide_el0)
            if msg:
                ulib.failed = True
                ulib.errors.append(msg)
                failed_mods.append(ulib)
        ulib_obj, exported = embed_userlib(bdir)

    for m in failed_mods:
        print(f"\n==== MODULE FAILED: {m.rel} ====")
        for e in m.errors:
            sys.stdout.write(e if e.endswith("\n") else e + "\n")
    if failed_mods and args.strict:
        # Stop here: no link, and no kernel8.img left over from an earlier
        # build that a later `czterm update` or mkimage could pick up.
        for f in ("kernel8.elf", "kernel8.img"):
            p = os.path.join(bdir, f)
            if os.path.exists(p):
                os.remove(p)
        print("\nFAILED MODULES: " + ", ".join(m.rel for m in failed_mods)
              + "\nBUILD FAILED (--strict: not linked, kernel8.img removed)")
        return 1
    if failed_mods:
        print("\nFAILED MODULES: " + ", ".join(m.rel for m in failed_mods)
              + "  (previous archives, if any, were linked instead)")

    # link
    elf = os.path.join(bdir, "kernel8.elf")
    img = os.path.join(bdir, "kernel8.img")
    mapf = os.path.join(bdir, "kernel8.map")
    ld = ["-T", "kernel/arch/linker.ld", "-nostdlib", "-static", "-Wl,--gc-sections",
          "-Wl,-Map=" + mapf, "-Wl,--no-warn-rwx-segments", "-Wl,-z,max-page-size=4096"]
    if not args.strict:
        # Tolerate symbols of modules that are not written yet: they resolve to
        # 0 and fault loudly at runtime (page 0 is unmapped by the MMU setup).
        ld += ["-Wl,--unresolved-symbols=ignore-all"]
    runtime = [args.web] if args.web else []
    if args.oxide:
        if "CZ_OXIDE_METRICS" in args.D:
            ld.append("-Wl,--wrap=tcp_rexmit_rto_commit,--wrap=tcp_rexmit_fast")
        target = "aarch64-unknown-none"
        dest = os.path.abspath(os.path.join(bdir, "oxide"))
        search = os.path.abspath(os.path.join(bdir, "gen", "lib_node", "libmemchr.rlib"))
        features = ["shell"]
        if "CZ_OXIDE_WORKERS" in args.D:
            features.append("workers")
        if "CZ_ZCLAW" in args.D:
            features.append("zclaw")
        if "CZ_OXIDE_SOURCE_BUILTINS" not in args.D:
            features.append("static-builtins")
        if args.web:
            features.append("web")
        subprocess.run(["cargo", "rustc", "--release", "--locked", "--offline",
                        "--features", ",".join(features), "--manifest-path", "lib/oxide/Cargo.toml",
                        "--target-dir", dest, "--target", target, "--", "--extern", f"memchr={search}"], check=True,
                       env=dict(os.environ, RUSTFLAGS="-C target-cpu=cortex-a53"))
        runtime.append(os.path.join(dest, target, "release", "libcz_source.a"))
    cmd = [CC] + ARCH_FLAGS + ld + ["-o", elf] + ([ulib_obj] if ulib_obj else []) + \
          ["-Wl,--whole-archive"] + linked + \
          ["-Wl,--no-whole-archive", *runtime, libgcc()]
    r = sh(cmd)
    if r.returncode != 0:
        sys.stdout.write(r.stdout)
        print("LINK FAILED")
        return 2
    if r.stdout.strip():
        sys.stdout.write(r.stdout)
    und = sh([NM, "-u", elf]).stdout.split()
    und = [u for u in und if u not in ("U", "w")]
    if und:
        print("UNRESOLVED SYMBOLS (call -> fault at address 0): " + " ".join(sorted(set(und))))
        if args.strict:
            return 1
    r = sh([OBJCOPY, "-O", "binary", elf, img])
    if r.returncode != 0:
        sys.stdout.write(r.stdout)
        return 2
    bid = stamp_build_id(elf, img)
    stamp_repo(elf, img)
    sz = sh([SIZE, elf]).stdout.strip().splitlines()
    print(f"OK {img} ({os.path.getsize(img)} bytes) modules={len(linked)}  " + (sz[-1] if sz else "")
          + (f"  build-id {bid}" if bid else ""))
    app_failed = False
    for m in mods:
        if not m.cfg.get("elfapp") or m.failed or (only and m.rel not in only):
            continue
        name = m.cfg["elfapp"] if isinstance(m.cfg["elfapp"], str) else os.path.basename(m.rel)
        out = os.path.join(bdir, "elfapps", name + ".elf")
        msg = link_elfapp([obj_path(objdir, m, s) for s in m.sources], out, exported)
        if msg and skip and msg.startswith(UNEXPORTED):
            print(f"note: ELF app {m.rel} not linked: it needs modules left out with --skip")
        elif msg:
            print(f"\n==== ELF APP FAILED: {m.rel} ====\n{msg}")
            app_failed = True
        else:
            print(f"OK {out} ({os.path.getsize(out)} bytes)")
    if (failed_mods or app_failed) and args.strict:
        return 1
    return 0


def obj_path(objdir, m, src):
    """An ELF app may share sources with the kernel (its "sources" can name
    files of other modules), compiled with other flags: a directory of its own."""
    return os.path.join(objdir, "elfapp", os.path.basename(m.rel), src + ".o") if m.cfg.get("elfapp") \
        else os.path.join(objdir, src + ".o")


def userlib_jobs(ulib, mods, bdir, incs, extra_d, jobs):
    """Add the compile jobs of libcz to jobs.  Returns [(object, module, take whole?)]."""
    byrel = {m.rel: m for m in mods}
    own = ["-I" + ulib.rel] + ["-I" + os.path.normpath(p) for p in ulib.cfg.get("include", [])]
    uflags = list(ulib.cfg.get("cflags", []))
    out = []
    for use in [{"module": ulib.rel}] + ulib.cfg.get("uses", []):
        m = byrel.get(use["module"])
        if m is None:
            ulib.failed = True
            ulib.errors.append(f"{ulib.rel} needs the module {use['module']} (left out with --skip?)")
            continue
        flags = incs + own + (["-I" + os.path.normpath(p) for p in m.cfg.get("include", [])] +
                              list(m.cfg.get("cflags", [])) if m is not ulib else []) + uflags + extra_d
        for src in m.sources:
            rel = os.path.relpath(src, m.rel)
            if use.get("only") and not any(fnmatch.fnmatch(rel, p) for p in use["only"]):
                continue
            if any(fnmatch.fnmatch(rel, p) for p in use.get("exclude", [])):
                continue
            obj = os.path.join(bdir, "uobj", src + ".o")
            dep = os.path.join(bdir, "uobj", src + ".d")
            os.makedirs(os.path.dirname(obj), exist_ok=True)
            if src.endswith(".cpp"):
                cmd = [CXX] + ULIB_CXXFLAGS + flags + list(m.cfg.get("cxxflags", []))
            else:
                cmd = [CC] + (BASE_ASFLAGS if src.endswith(".S") else ULIB_CFLAGS) + flags
            cmd += ["-MMD", "-MP", "-MF", dep, "-c", src, "-o", obj]
            jobs.append((ulib, src, obj, dep, cmd))
            out.append((obj, m, not use.get("archive")))
    return out


def defined_symbols(objs):
    names = set()
    for line in sh([NM, "-g", "--defined-only", "-P"] + objs).stdout.splitlines():
        parts = line.split()
        if len(parts) >= 2 and not line.rstrip().endswith(":"):
            names.add(parts[0])
    return names


def oxide_pic_archive(src, out):
    """The bare-metal Rust sysroot is prebuilt without PIC, even with
    RUSTFLAGS. Move only pointer tables needing absolute fixups to private
    data. Keep -z text and leave all executable pages shareable."""
    r = sh([CROSS + "readelf", "-rW", src], env=dict(os.environ, LC_ALL="C"))
    if r.returncode:
        return r.stdout or "readelf failed on the Oxide archive"
    tables = set()
    section = None
    for line in r.stdout.splitlines():
        if line.startswith(("File:", "Relocation section")):
            section = re.match(r"Relocation section '\.rela(\.rodata[^']*)'", line)
        elif section and "R_AARCH64_ABS64" in line:
            tables.add(section.group(1))
    rename = []
    for name in sorted(tables):
        rename += ["--rename-section", f"{name}=.data.rel.ro{name},alloc,load,data,contents"]
    r = sh([OBJCOPY, *rename, src, out])
    if r.returncode:
        return r.stdout or "could not prepare the Oxide archive"


def link_userlib(objs, bdir, oxide_el0=False):
    """build/<v>/libcz.so (stripped) and libcz.debug.so.  Returns None or the error text."""
    whole = [o for o, _, w in objs if w]
    libc = [o for o, m, w in objs if w and (m.rel + "/").startswith("lib/libc/")]
    names = {n for n in defined_symbols(whole)
             if n.startswith(("cz_", "ak_")) and not n.startswith(("cz__", "cz_mbox_"))}
    names.discard("cz_vc_dispatch_ssbo")  # private bridge used by glDispatchCompute
    names |= defined_symbols(libc) | {"cz__ustart", "cz__uthread"}
    gl = [o for o, m, w in objs if w and m.rel in ("gui/tinygl", "gui/webgl")]      # glBegin(), ... (cz/gl.h)
    names |= {n for n in defined_symbols(gl) if re.match(r"gl[A-Z]", n)} if gl else set()
    names |= {n for n in defined_symbols(whole) if n.startswith("cJSON_")}
    runtime = []
    if oxide_el0:
        # Keep the PIC runtime separate from the optional kernel shell. Only
        # the C evaluator enters the dynamic symbol table, never Rust internals.
        target = "aarch64-unknown-none"
        dest = os.path.abspath(os.path.join(bdir, "oxide-el0"))
        r = sh(["cargo", "rustc", "--release", "--locked", "--offline", "--no-default-features",
                "--features", "el0", "--manifest-path", "lib/oxide/Cargo.toml",
                "--target-dir", dest, "--target", target],
               env=dict(os.environ, RUSTFLAGS="-C target-cpu=cortex-a53 -C relocation-model=pic"))
        if r.returncode:
            return r.stdout or "could not build the EL0 Oxide runtime"
        names.update(("cz_oxide_eval", "cz_oxide_eval_reset"))
        runtime_archive = os.path.join(dest, "oxide-pic.a")
        error = oxide_pic_archive(os.path.join(dest, target, "release", "libcz_source.a"), runtime_archive)
        if error:
            return error
        runtime = ["-Wl,-u,cz_oxide_eval", "-Wl,-u,cz_oxide_eval_reset", runtime_archive]
    ver = os.path.join(bdir, "libcz.ver")
    with open(ver, "w") as f:
        f.write("{ global:\n" + "".join(f"  {n};\n" for n in sorted(names)) + "local: *; };\n")
    arch = os.path.join(bdir, "libcz-parts.a")
    if os.path.exists(arch):
        os.remove(arch)
    parts = [o for o, _, w in objs if not w]
    if parts:
        r = sh([AR, "rcsD", arch] + parts)
        if r.returncode != 0:
            return r.stdout
    full, out = os.path.join(bdir, "libcz.debug.so"), os.path.join(bdir, "libcz.so")
    r = sh([CC] + ARCH_FLAGS + APP_LDFLAGS + ["-Wl,-z,defs", "-Wl,-Bsymbolic", "-Wl,--gc-sections",
           "-Wl,--version-script=" + ver, "-o", full] + whole + runtime + ([arch] if parts else []) + [libgcc()])
    if r.returncode != 0:
        return r.stdout
    if r.stdout.strip():
        sys.stdout.write(r.stdout)
    tmp = out + ".tmp"
    r = sh([OBJCOPY, "--strip-all", full, tmp])
    if r.returncode != 0:
        return r.stdout
    with open(tmp, "rb") as f:
        new = f.read()
    if os.path.exists(out):
        with open(out, "rb") as f:
            if f.read() == new:
                os.remove(tmp)
                return None
    os.replace(tmp, out)
    return None


def embed_userlib(bdir):
    """The object that holds libcz.so for services/elf, and the names it
    exports (also written to exports.txt).  (None, empty) without a libcz."""
    so = os.path.join(bdir, "libcz.so")
    if not os.path.exists(so):
        return None, set()
    names = {line.split()[0] for line in sh([NM, "-D", "--defined-only", "-P", so]).stdout.splitlines() if line}
    names -= {"cz__ustart", "cz__uthread"}
    with open(os.path.join(bdir, "exports.txt"), "w") as f:
        f.write("\n".join(sorted(names)) + "\n")
    src, obj = os.path.join(bdir, "libcz-embed.S"), os.path.join(bdir, "libcz-embed.o")
    if not os.path.exists(obj) or os.path.getmtime(obj) <= os.path.getmtime(so):
        with open(src, "w") as f:
            f.write("/* generated by tools/build.py: the library of ELF apps (services/elf/proc.c) */\n"
                    '\t.section .rodata.libcz, "a"\n\t.balign 64\n\t.global cz_libcz_start, cz_libcz_end\n'
                    f'cz_libcz_start:\n\t.incbin "{so}"\ncz_libcz_end:\n')
        r = sh([CC] + BASE_ASFLAGS + ["-c", src, "-o", obj])
        if r.returncode != 0:
            sys.stdout.write(r.stdout)
            return None, names
    return obj, names


UNEXPORTED = "uses symbols libcz does not have"


def link_elfapp(objs, out, exported=None):
    """Link an ELF app (position-independent shared object) from its objects
    into out, stripped of debug info (out minus .elf plus .debug.elf keeps
    it).  exported: the names libcz exports, to refuse an app that uses
    anything else.  Returns None, or the error text."""
    os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
    full = out[:-4] + ".debug.elf" if out.endswith(".elf") else out + ".debug"
    for f in (out, full):              # no stale app on the card when this fails
        if os.path.exists(f):
            os.remove(f)
    r = sh([CC] + ARCH_FLAGS + APP_LDFLAGS + ["-o", full] + objs + [libgcc()])
    if r.returncode != 0:
        return r.stdout
    if exported is not None:
        und = []
        for line in sh([NM, "-D", "--undefined-only", "-P", full]).stdout.splitlines():
            parts = line.split()
            if len(parts) >= 2 and parts[1] == "U" and parts[0] not in exported:
                und.append(parts[0])
        if und:
            return UNEXPORTED + " (exports.txt lists what apps can use): " + " ".join(sorted(und))
    r = sh([OBJCOPY, "--strip-debug", full, out])
    if r.returncode != 0:
        return r.stdout
    return None


BUILD_ID_PLACEHOLDER = b"CZBUILDID=" + b"0" * 16 + b"\0"


def stamp_build_id(elf, img):
    """Give every link its own build id: replace the zeros of the placeholder
    marker (services/update/buildid.c) in kernel8.elf and kernel8.img with 16
    random hex digits.  The kernel reports it (cz_build_id()), the updater
    uses it to recognise its trial boot (docs/modules/update.md)."""
    bid = os.urandom(8).hex()
    where = []
    for path in (elf, img):
        with open(path, "rb") as f:
            data = f.read()
        i = data.find(BUILD_ID_PLACEHOLDER)
        if i < 0 or data.find(BUILD_ID_PLACEHOLDER, i + 1) >= 0:
            return None                  # no (or an ambiguous) marker: module not linked
        where.append((path, i))
    for path, i in where:
        with open(path, "r+b") as f:
            f.seek(i + 10)
            f.write(bid.encode())
    with open(os.path.join(os.path.dirname(img), "kernel8.buildid"), "w") as f:
        f.write(bid + "\n")
    return bid


REPO_MARKER = b"CZUPDREPO="
REPO_MAX = 64


def update_repo():
    """owner/repo of the GitHub repository this build comes from: $CZ_UPDATE_REPO
    (empty: none), $GITHUB_REPOSITORY (CI), else the git remote "origin" if it is
    on github.com.  Online updates look for releases there
    (services/update/buildid.c, docs/modules/update.md)."""
    import re
    rx = re.compile(r"^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$")
    for var in ("CZ_UPDATE_REPO", "GITHUB_REPOSITORY"):
        if var in os.environ:
            v = os.environ[var].strip()
            return v if rx.match(v) and len(v) < REPO_MAX else ""
    try:
        url = subprocess.run(["git", "-C", ROOT, "remote", "get-url", "origin"], capture_output=True,
                             text=True, timeout=10).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return ""
    m = re.match(r"^(?:https://github\.com/|git@github\.com:|ssh://git@github\.com/)([^/]+/[^/]+?)(?:\.git)?/?$", url)
    return m.group(1) if m and rx.match(m.group(1)) and len(m.group(1)) < REPO_MAX else ""


def stamp_repo(elf, img):
    """Write update_repo() after the CZUPDREPO= marker of kernel8.elf and kernel8.img."""
    repo = update_repo().encode()
    for path in (elf, img):
        with open(path, "rb") as f:
            data = f.read()
        i = data.find(REPO_MARKER)
        if i < 0 or data.find(REPO_MARKER, i + 1) >= 0:
            return None
        with open(path, "r+b") as f:
            f.seek(i + len(REPO_MARKER))
            f.write(repo + b"\0" * (REPO_MAX - len(repo)))
    return repo.decode()


def _members_file(lib):
    return lib + ".members"


def _write_members(lib, objs):
    with open(_members_file(lib), "w") as f:
        f.write("\n".join(sorted(objs)))


def _lib_members_changed(lib, objs):
    try:
        with open(_members_file(lib)) as f:
            return f.read() != "\n".join(sorted(objs))
    except OSError:
        return True


if __name__ == "__main__":
    sys.exit(main())
