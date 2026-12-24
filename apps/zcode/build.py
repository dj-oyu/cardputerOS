"""Build the opt-in editor through the existing module generator hook."""
import json
import os
from pathlib import Path
import subprocess
import sys

out = Path(sys.argv[sys.argv.index("--out") + 1])
flags = sys.argv[sys.argv.index("--") + 1:]
if "-DCZ_ZCODE" not in flags:
    print("{}")
    sys.exit(0)

# Keep LLVM's assembly out of the C preprocessor. The .include also lets
# the assembler track the generated file without changing the kernel linker.
asm = out / "editor.s"
atlas = []
if "-DCZ_ZCLAW" in flags:
    atlas.extend(["--cfg", "zclaw"])
if "-DCZ_CZGITFS" in flags:
    atlas.extend(["--cfg", "czgitfs"])
if "-DCZ_NODE" in flags or "-DCZ_OXIDE_SHELL" in flags:
    atlas.extend(["--cfg", "node"])
if "-DCZ_SELFTEST_ESBUILD" in flags:
    atlas.extend(["--cfg", "esbuild"])
if "-DCZ_OXIDE_CZC" in flags:
    atlas.extend(["--cfg", "czc"])
checker = "-DCZ_TYPESCRIPT" in flags or "-DCZ_OXIDE_SHELL" in flags
if "-DCZ_OXIDE_CZC" in flags and checker:
    atlas.extend(["--cfg", "inlays"])
if checker:
    atlas.extend(["--cfg", "typescript"])
if "-DCZ_IME_SKK" in flags:
    atlas.extend(["--cfg", "shared_ime"])
if os.environ.get("ZCODE_HEAP_PROFILE") == "1":
    atlas.extend(["--cfg", "heap_profile"])
if os.environ.get("ZCODE_TEST_SLOW_SAVE") == "1":
    atlas.extend(["--cfg", "slow_save"])
if os.environ.get("ZCODE_BENCH") == "1":
    atlas.extend(["--cfg","rope_bench"])
if os.environ.get("ZCODE_FONT"):
    os.environ["ZCODE_FONT"] = str(Path(os.environ["ZCODE_FONT"]).resolve(strict=True))
    atlas.extend(["--cfg", "atlas"])
from rope_build import build
target = ["--target=aarch64-unknown-none", "-Cpanic=abort"]
# rustc writes transient LTO files into its cwd. Isolate concurrent
# configurations so a plain editor cannot link the czgitfs assembly.
deps = build(out.resolve() / "rope", target)
subprocess.run(["rustc", "--edition=2021", *target, *deps,
                *atlas,
                "--crate-type=staticlib", "-Clto=fat",
                "-Ccodegen-units=1", "-Copt-level=s",
                # Request link too so fat LTO includes core and alloc in the assembly.
                "--emit=asm=editor.s,link=editor.a",
                Path("apps/zcode/editor.rs").resolve()], cwd=out, check=True)
wrapper = out / "zcode_rust.S"
wrapper.write_text(f'.include "{asm}"\n')
print(json.dumps({"sources": [str(wrapper)]}))
