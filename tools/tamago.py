"""Build a freestanding SD probe with an explicitly installed TamaGo toolchain."""
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys

tsgo = "-DCZ_SELFTEST_TSGO" in sys.argv
check = "-DCZ_SELFTEST_TSGO_CHECK" in sys.argv
emit = "-DCZ_SELFTEST_TSGO_EMIT" in sys.argv
esbuild = "-DCZ_SELFTEST_ESBUILD" in sys.argv
oxide = "-DCZ_OXIDE_CZC" in sys.argv
if oxide and not (esbuild and tsgo and check and not emit):
    sys.exit("CZ_OXIDE_CZC requires esbuild and tsgo check without emit")
if esbuild and ((tsgo and not oxide) or not {"-DCZ_SELFTEST_TAMAGO", "-DCZ_POOL_RESIDENT"}.issubset(sys.argv)):
    sys.exit("Use a separate esbuild probe with CZ_POOL_RESIDENT and CZ_SELFTEST_TAMAGO")
if emit and not check:
    sys.exit("CZ_SELFTEST_TSGO_EMIT requires CZ_SELFTEST_TSGO_CHECK")
if check and not tsgo:
    sys.exit("CZ_SELFTEST_TSGO_CHECK requires CZ_SELFTEST_TSGO")
if tsgo and not {"-DCZ_SELFTEST_TAMAGO", "-DCZ_POOL_RESIDENT"}.issubset(sys.argv):
    sys.exit("CZ_SELFTEST_TSGO requires CZ_POOL_RESIDENT and CZ_SELFTEST_TAMAGO")
if "-DCZ_SELFTEST_TAMAGO" not in sys.argv:
    print("{}")
    sys.exit(0)

out = Path(sys.argv[sys.argv.index("--out") + 1])
go = os.environ["TAMAGO"]
env = dict(os.environ, GOOS="tamago", GOARCH="arm64", CGO_ENABLED="0",
           GOOSPKG="cardputer.local/probe", GOTOOLCHAIN="local", GOPROXY="off",
           GOWORK="off", GOFLAGS="")
elf = out / "probe.elf"
base = 0x04000000
arena_file = "arena_check.go" if check or esbuild else "arena_base.go"
if oxide:
    arena_file = "arena_oxide.go"
arena_source = (Path("lib/tamago/goos") / arena_file).read_text()
arena = int(re.search(r"^const arenaMiB = (\d+)$", arena_source, re.M)[1]) << 20
flags = []
sources = ["main.go"]
if esbuild:
    import zipfile
    name = "github.com/evanw/esbuild"
    version = "v0.25.12"
    archive = Path("build/esdeps/es.zip")
    if not archive.exists() or hashlib.sha256(archive.read_bytes()).hexdigest() != (
            "841de17476284796baae9949f058c9ac1bec8aeab745c099e7bc10135dc200b9"):
        sys.exit(f"Expected https://proxy.golang.org/{name}/@v/{version}.zip in {archive}")
    with zipfile.ZipFile(archive) as z:
        z.extractall(out / "deps")
    module = (out / "deps" / f"{name}@{version}").resolve()
    (out / "esbuild.LICENSE.md").write_bytes((module / "LICENSE.md").read_bytes())
    mod = (out / "probe.mod").resolve()
    mod.write_text(Path("lib/tamago/go.mod").read_text() +
                   f'\nrequire {name} {version}\nreplace {name} => {json.dumps(module.as_posix())}\n')
    flags = ["-mod=readonly", f"-modfile={mod}", "-tags=tscheck,czesbuild"]
    sources.append("oxide_bundle.go" if oxide else "bundle.go")
if tsgo:
    sources.append("diagnostics.go")
    import tsgo_deps
    tsgo_deps.check(out)
    env["GOMODCACHE"] = str(tsgo_deps.CACHE)
    env["GOOSPKG"] = "github.com/microsoft/typescript-go/cardputer"
    # Go disallows overlays inside GOMODCACHE. Adapt only the verified
    # archive in this build directory, never modify the shared module cache.
    import zipfile
    name = "github.com/microsoft/typescript-go"
    version, _ = tsgo_deps.modules()[name]
    with zipfile.ZipFile(tsgo_deps.CACHE / "cache/download" / name / "@v" / (version + ".zip")) as z:
        z.extractall(out / "deps")
    module = (out / "deps" / f"{name}@{version}").resolve()
    def add_checkpoints(package, struct, method, counter, filename=None):
        source = module / f"internal/{package}/{filename or package}.go"
        code = source.read_text()
        for anchor, addition in [
            ("import (\n", '\t"runtime/goos"\n'),
            (f"type {struct} struct {{\n", "\tczSteps uint8\n"),
            (method + " {\n", f"\t{counter}.czSteps++\n\tif {counter}.czSteps == 0 {{ goos.Yield() }}\n"),
        ]:
            if code.count(anchor) != 1:
                sys.exit(f"Review tsgo cancellation checkpoints in {source}")
            code = code.replace(anchor, anchor + addition)
        source.write_text(code)

    add_checkpoints("parser", "Parser", "func (p *Parser) nextToken() ast.Kind", "p")
    add_checkpoints("binder", "Binder", "func (b *Binder) bind(node *ast.Node) bool", "b")
    if check:
        add_checkpoints("checker", "Checker", "func (c *Checker) checkSourceElement(node *ast.Node) bool", "c")
        # Keep the declarations in the SD executable, identical for both runs.
        libs = module / "internal/bundled/libs"
        names = ["lib.es5.d.ts", "lib.decorators.d.ts", "lib.decorators.legacy.d.ts"]
        (libs / "czlib.go").write_text('package libs\nimport _ "embed"\n' + "".join(
            f'//go:embed {name}\nvar {ident} string\n'
            for name, ident in zip(names, ["ES5", "Decorators", "Legacy"])))
        if oxide:
            (libs / "cardputer.d.ts").write_bytes(Path("lib/typescript/ui.d.ts").read_bytes())
            with (libs / "czlib.go").open("a") as f:
                f.write('//go:embed lib.es2018.regexp.d.ts\nvar RegExp2018 string\n')
                f.write('//go:embed cardputer.d.ts\nvar CardputerUI string\n')
        sources.append("oxide_check.go" if oxide else "check.go")
    if emit:
        add_checkpoints("transformers/tstransforms", "TypeEraserTransformer",
                        "func (tx *TypeEraserTransformer) visit(node *ast.Node) *ast.Node", "tx", "typeeraser")
        add_checkpoints("printer", "Printer", "func (p *Printer) emitStatement(node *ast.Statement)", "p")
        sources.append("emit.go")
    mod = (out / "probe.mod").resolve()
    mod.write_text((tsgo_deps.MOD / "tsgo.mod").read_text() +
                   f'\nreplace {name} => {json.dumps(module.as_posix())}\n')
    mod.with_suffix(".sum").write_bytes((tsgo_deps.MOD / "tsgo.sum").read_bytes())
    flags = ["-mod=readonly", f"-modfile={mod}", "-tags=tsgo,tscheck" if check else "-tags=tsgo"]
    if oxide:
        # Enable lazy module loading for this private copy of esbuild.
        es = (out / "deps/github.com/evanw/esbuild@v0.25.12").resolve()
        em = es / "go.mod"
        em.write_text(em.read_text().replace("go 1.13", "go 1.27"))
        with mod.open("a") as f:
            print("require github.com/evanw/esbuild v0.25.12", file=f)
            print("replace github.com/evanw/esbuild => " + json.dumps(es.as_posix()), file=f)
        flags[-1] = "-tags=tsgo,tscheck,czesbuild,czoxide"
        sources.append("oxide_hints.go")
    else:
        sources.append("tsgo.go")
subprocess.run([go, "build", "-p", "4", "-buildvcs=false", *flags, "-ldflags", f"-T {base+65536:#x} -R 0x1000",
                "-o", elf.resolve(), *sources], cwd="lib/tamago", env=env, check=True)
cross = os.environ.get("CROSS", "aarch64-elf-")
def inspect(*cmd):
    return subprocess.check_output([cross + cmd[0], *cmd[1:], elf], text=True)

if inspect("nm", "-u").strip() or re.search(r"\bsvc\s+", inspect("objdump", "-d")):
    sys.exit("TamaGo probe contains unresolved symbols or system calls")

# Flatten PT_LOAD in the build, never interpret arbitrary ELF metadata in the OS.
raw = elf.read_bytes()
entry, phoff = struct.unpack_from("<QQ", raw, 24)
stride, count = struct.unpack_from("<HH", raw, 54)
image = bytearray()
executable = False
writable = []
for i in range(count):
    kind, flags, offset, addr, _, size, mem, _ = struct.unpack_from("<II6Q", raw, phoff+i*stride)
    if kind in (2, 3):
        sys.exit("Unexpected dynamic linkage")
    if kind != 1:
        continue
    pos = addr - base
    if not (len(image) <= pos and pos >= 4096 and size <= mem and
            pos + mem <= arena-65536 and offset + size <= len(raw)):
        sys.exit("Unexpected PT_LOAD layout")
    if flags & 2:
        writable.append((addr, addr + mem))
    executable |= bool(flags & 1 and addr <= entry < addr + size)
    image.extend(bytes(pos - len(image)))
    image.extend(raw[offset:offset+size])
if not executable:
    sys.exit("Bad entry point")
(out / "probe.bin").write_bytes(image)
digest = hashlib.sha256(image).digest()
header = f"""#define PROBE_BASE 0x{base:x}ul
#define PROBE_ENTRY 0x{entry:x}ul
#define PROBE_SIZE {len(image)}u
#define ARENA_SIZE {arena}u
static const u8 expected[32] = {{{','.join(map(str, digest))}}};
"""
if check or esbuild:
    # TamaGo's sbrk keeps the high-water mark even when a GC frees pages.
    # Resolve its address from the exact image whose digest we just pinned.
    match = re.search(r"^([0-9a-fA-F]+) [Bb] runtime\.blocMax$", inspect("nm"), re.M)
    if not match or not any(lo <= int(match[1], 16) <= hi - 8 for lo, hi in writable):
        sys.exit("Cannot locate TamaGo runtime.blocMax inside a writable load segment")
    header += f"#define PROBE_BREAK_OFFSET {int(match[1], 16) - base}u\n"
(out / "probe.h").write_text(header)
print(f"TamaGo entry={entry:#x} size={len(image)} undefined=0 svc=0")
print(json.dumps({"include": [str(out)], "sources": ["lib/oxide/czc.c"] if oxide else []}))
