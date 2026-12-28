"""Compile pinned crate sources without Cargo build scripts or network access."""
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import tarfile

CRATES = {
    "smallvec-1.16.5": "149309498a5f7334b12ddae0cad8aba81ce785fe91755068867e017cf98fee46",
    "str_indices-0.4.4": "d08889ec5408683408db66ad89e0e1f93dff55c73a4ccc71c427d5b277ee47e6",
    "ropey-1.6.1": "93411e420bcd1a75ddd1dc3caf18c23155eda2c090631a85af21ba19e97093b5",
}


def freestanding(src):
    # Ropey 1.6.1 uses the 2015 edition. Keep its module paths intact.
    src = src.replace("use std::io;", "")
    src = re.sub(r"(?m)^    pub fn (from_reader|write_to)<", r"    #[cfg(any())]\n    pub fn \1<", src)
    src = src.replace("std::sync::Arc", "alloc::sync::Arc").replace("std::borrow::Cow", "alloc::borrow::Cow")
    src = src.replace("std::", "core::")
    src = src.replace("        sync::Arc,", "").replace("use core::{\n        mem::", "use alloc::sync::Arc;\n    use core::{\n        mem::")
    if "extern crate smallvec;" in src:
        src = "#![no_std]\n" + src.replace("extern crate smallvec;", "#[macro_use] extern crate alloc;\nextern crate smallvec;")
    return src + "\n#[allow(unused_imports)] use alloc::{string::{String,ToString},vec::Vec,borrow::ToOwned};\n"


def build(out, target=()):
    cache = Path(os.environ.get("CARGO_HOME", Path.home() / ".cargo")) / "registry/cache"
    deps = []
    for package, digest in CRATES.items():
        name = package.split("-")[0]
        archive = next(iter(cache.glob(f"*/{package}.crate")), Path("tools/cache") / (package + ".crate"))
        if not archive.is_file() or hashlib.sha256(archive.read_bytes()).hexdigest() != digest:
            raise SystemExit(f"Missing or invalid {package}.crate (see docs/modules/apps.md)")
        with tarfile.open(archive) as crate:
            for entry in crate:
                path = Path(entry.name)
                if not entry.isfile() or path.is_absolute() or ".." in path.parts or path.parts[0] != package:
                    continue
                if path.parts[1] != "src" and not path.name.startswith(("LICENSE", "README")):
                    continue
                dest = out / path
                dest.parent.mkdir(parents=True, exist_ok=True)
                data = crate.extractfile(entry).read()
                if name == "ropey" and path.suffix == ".rs":
                    data = freestanding(data.decode()).encode()
                dest.write_bytes(data)
        edition = {"ropey": "2015", "smallvec": "2018", "str_indices": "2021"}[name]
        lib = out / f"lib{name}.rlib"
        subprocess.run(["rustc", *target, "--crate-type=rlib", "--crate-name", name,
                        f"--edition={edition}", "--cap-lints=allow", "-Copt-level=s",
                        "-Cembed-bitcode=yes", *deps, out / package / "src/lib.rs", "-o", lib], check=True)
        deps.extend(["--extern", f"{name}={lib}"])
    return ["-L", f"dependency={out}", "--extern", f"ropey={lib}"]


if __name__ == "__main__":
    out = Path(sys.argv[1])
    args = build(out)
    subprocess.run(["rustc", "--edition=2021", "--test", "-Dwarnings", *args,
                    "apps/zcode/editor.rs", "-o", out / "editor-tests"], check=True)
