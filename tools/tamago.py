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
flags = []
sources = ["main.go"]
if tsgo:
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
    def add_checkpoints(package, struct, method, counter):
        source = module / f"internal/{package}/{package}.go"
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
    mod = (out / "probe.mod").resolve()
    mod.write_text((tsgo_deps.MOD / "tsgo.mod").read_text() +
                   f'\nreplace {name} => {json.dumps(module.as_posix())}\n')
    mod.with_suffix(".sum").write_bytes((tsgo_deps.MOD / "tsgo.sum").read_bytes())
    flags = ["-mod=readonly", f"-modfile={mod}", "-tags=tsgo"]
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
for i in range(count):
    kind, flags, offset, addr, _, size, mem, _ = struct.unpack_from("<II6Q", raw, phoff+i*stride)
    if kind in (2, 3):
        sys.exit("Unexpected dynamic linkage")
    if kind != 1:
        continue
    pos = addr - base
    if not (len(image) <= pos and pos >= 4096 and size <= mem and
            pos + mem <= (32 << 20)-65536 and offset + size <= len(raw)):
        sys.exit("Unexpected PT_LOAD layout")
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
static const u8 expected[32] = {{{','.join(map(str, digest))}}};
"""
(out / "probe.h").write_text(header)
print(f"TamaGo entry={entry:#x} size={len(image)} undefined=0 svc=0")
print(json.dumps({"include": [str(out)]}))
