"""When zcode is enabled its crate links the shared engine and Rust runtime."""
import json
from pathlib import Path
import subprocess
import sys

flags = sys.argv[sys.argv.index("--") + 1:]
if "-DCZ_IME_SKK" not in flags or "-DCZ_ZCODE" in flags:
    print("{}")
    sys.exit(0)

out = Path(sys.argv[sys.argv.index("--out") + 1])
asm = out / "skk.s"
subprocess.run(["rustc", "--edition=2021", "--target=aarch64-unknown-none",
                "--cfg", "shared_ime", "--crate-type=staticlib", "-Cpanic=abort",
                "-Clto=fat", "-Ccodegen-units=1", "-Copt-level=s",
                f"--emit=asm={asm},link={out / 'skk.a'}", "gui/ime/standalone.rs"], check=True)
wrapper = out / "skk_rust.S"
wrapper.write_text(f'.include "{asm}"\n')
print(json.dumps({"sources": [str(wrapper)]}))
