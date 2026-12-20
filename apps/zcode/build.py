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
if os.environ.get("ZCODE_FONT"):
    os.environ["ZCODE_FONT"] = str(Path(os.environ["ZCODE_FONT"]).resolve(strict=True))
    atlas = ["--cfg", "atlas"]
subprocess.run(["rustc", "--edition=2021", "--target=aarch64-unknown-none",
                *atlas,
                "--crate-type=staticlib", "-Cpanic=abort", "-Clto=fat",
                "-Ccodegen-units=1", "-Copt-level=s",
                # Request link too so fat LTO includes core and alloc in the assembly.
                f"--emit=asm={asm},link={out / 'editor.a'}",
                "apps/zcode/editor.rs"], check=True)
wrapper = out / "zcode_rust.S"
wrapper.write_text(f'.include "{asm}"\n')
print(json.dumps({"sources": [str(wrapper)]}))
