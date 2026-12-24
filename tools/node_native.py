"""Build the freestanding search, WebSocket and zlib helpers used by Oxide."""
import hashlib
import json
import os
import subprocess
from pathlib import Path
import sys
import tarfile

flags = sys.argv[sys.argv.index("--") + 1:]
if "-DCZ_OXIDE_SHELL" not in flags:
    print("{}")
    sys.exit(0)

out = Path(sys.argv[sys.argv.index("--out") + 1])
deps = Path(os.environ.get("CZ_TS_DEPS", "build/ts"))


def write(name, data):
    path = out / name
    if not path.exists() or path.read_bytes() != data:
        path.write_bytes(data)
    return str(path)


def archive(name, digest):
    path = deps / name
    if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
        raise ValueError(f"Unexpected {path}")
    return tarfile.open(path)


# Compile the no_std search library directly for the target, without
# cargo build scripts or a host executable.
with archive("memchr.crate", "cf8baf1c55e62ffcace7a9f06f4bd9cd3f0c4beb022d3b367256b91b87513d98") as ar:
    for entry in ar:
        if entry.isfile() and entry.name.startswith("memchr-2.8.3/"):
            (out / entry.name).parent.mkdir(parents=True, exist_ok=True)
            write(entry.name, ar.extractfile(entry).read())
search = out / "libmemchr.rlib"
subprocess.run(["rustc", "--edition=2021", "--target=aarch64-unknown-none",
                "--crate-name=memchr", "--crate-type=rlib", "-Cpanic=abort",
                "-Copt-level=3", "-Adeprecated", "-Adead-code",
                out / "memchr-2.8.3/src/lib.rs", "-o", search], check=True)

asm = out / "frames.s"
subprocess.run(["rustc", "--edition=2021", "--target=aarch64-unknown-none",
                "--out-dir", out, "--crate-type=lib", f"--emit=asm={asm}",
                "-Cpanic=abort", "-Copt-level=s", "-Dwarnings", "lib/node/frames.rs"], check=True)
# The digest makes incremental builds notice changes to the assembler include.
digest = hashlib.sha256(asm.read_bytes()).hexdigest()
sources = [write("frames_rust.S", f'/* {digest} */\n.include "{asm}"\n'.encode())]

# The streaming codec needs neither gzFile nor a host filesystem.
units = {"adler32.c", "crc32.c", "deflate.c", "trees.c", "zutil.c",
         "inflate.c", "inftrees.c", "inffast.c"}
(out / "zlib").mkdir(exist_ok=True)
with archive("zlib.tar.gz", "02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584") as ar:
    for item in ar:
        p = Path(item.name)
        if str(p.parent) != "zlib-1.4":
            continue
        if p.name in units or p.suffix == ".h" or p.name == "LICENSE":
            write("zlib/" + p.name, ar.extractfile(item).read())
        if p.name in units:
            wrapper = '#include "codec_config.h"\n#include "zlib/' + p.name + '"\n'
            sources.append(write("node_z_" + p.name, wrapper.encode()))
write("codec_config.h", b"""#include <string.h>
#define Z_SOLO
#define Z_U4 unsigned
#define Z_U8 unsigned long
#define HAVE_MEMCPY
""")

print(json.dumps({"sources": sources, "include": [str(out)]}))
