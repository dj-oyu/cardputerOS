"""Build a local-only glyph atlas with an existing Linux zcode checkout."""
from pathlib import Path
import json
import subprocess
import sys

root, dest = map(Path, sys.argv[1:])
dest = dest.resolve()
work = dest.parent / "fontpack"
work.mkdir(parents=True, exist_ok=True)
manifest = work / "Cargo.toml"
src = Path(__file__).with_suffix(".rs").resolve()
dep = (root / "crates/zc-font").resolve()
manifest.write_text(f"""[workspace]
[package]
name = "zcode-fontpack"
version = "0.1.0"
edition = "2021"
[[bin]]
name = "fontpack"
path = {json.dumps(str(src))}
[dependencies]
zc-font = {{path = {json.dumps(str(dep))}}}
""")
subprocess.run(["cargo", "run", "--offline", "--manifest-path", str(manifest),
                "--release", "-j2", "--", str(dest)], check=True)
