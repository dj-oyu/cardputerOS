"""Build the freestanding QuickJS-NG core. The compiler lives on SD."""
import hashlib
import json
import os
from pathlib import Path
import sys
import tarfile

flags = sys.argv[sys.argv.index("--") + 1:]
node = Path(sys.argv[sys.argv.index("--module") + 1]).name == "node"
if ("-DCZ_NODE" if node else "-DCZ_TYPESCRIPT") not in flags:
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


sources = []
with archive("q.crate", "cee271d0eeba64f0915b846cb7ae02e16faf3dfdffdca91731101d9d30fe3423") as ar:
    for item in ar:
        p = Path(item.name)
        if str(p.parent) != "rquickjs-sys-0.14.0/quickjs":
            continue
        if p.name in ("quickjs.c", "libregexp.c", "libunicode.c", "dtoa.c"):
            # Both hosts need headers. Link just one copy of the engine.
            if node and "-DCZ_TYPESCRIPT" in flags:
                continue
            sources.append(str(out / p.name))
        elif p.suffix != ".h" and p.name != "LICENSE":
            continue
        data = ar.extractfile(item).read()
        if p.name == "cutils.h":
            # Select the threadless implementation, preserving native stack checks.
            data = data.replace(b"defined(EMSCRIPTEN)", b"defined(__CARDPUTER_OS__)")
            a = data.index(b"{", data.index(b"static inline size_t js__malloc_usable_size"))
            b = data.index(b"\n}", a)
            data = b"#include <cz/mem.h>\n" + data[:a] + b"{ return cz_malloc_usable_size((void *)ptr);" + data[b:]
            data = data.replace(b"defined(__linux__)", b"0")
        if p.name == "quickjs.c":
            # Mark intentional switch fallthroughs in the pinned source for GCC.
            for line in (b"c = (uint32_t)p[i+2];", b"b = (uint32_t)p[i+1];",
                         b"// fallthru\n    }\n    default:\n        return false;",
                         b"if (JS_IsFunction(ctx, val))\n            break;\n    case JS_TAG_STRING:"):
                assert data.count(line) == 1
                end = line.find(b"\n    default:")
                if end < 0:
                    end = line.find(b"\n    case ")
                if end < 0:
                    end = len(line)
                data = data.replace(line, line[:end] + b" /* fall through */" + line[end:])
            data = data.replace(b"#define CONFIG_ATOMICS\n", b"")
            token = b"static __exception int next_token(JSParseState *s)\n{"
            assert data.count(token) == 1
            data = data.replace(token, token + b"\n    if (js_poll_interrupts(s->ctx)) return -1;")
        write(p.name, data)

print(json.dumps({"sources": sources, "include": [str(out)]}))
