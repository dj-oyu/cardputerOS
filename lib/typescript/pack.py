"""Prepare the replaceable SD tool directory without rebuilding the OS."""
import argparse
import hashlib
from pathlib import Path
import shutil
import tarfile

parser = argparse.ArgumentParser()
parser.add_argument("tgz", type=Path)
parser.add_argument("dest", type=Path)
parser.add_argument("--node", action="store_true", help="include the SD runtime declarations")
args = parser.parse_args()
if hashlib.sha256(args.tgz.read_bytes()).hexdigest() != "10e108c9cf7d5f2879053dff18515fb405abf2ccef63eaaf017d9c571687a1d3":
    parser.error("Expected typescript-5.9.3.tgz")
args.dest.mkdir(parents=True, exist_ok=True)
with tarfile.open(args.tgz) as ar:
    for name in ["lib/typescript.js", "lib/lib.es5.d.ts", "LICENSE.txt", "ThirdPartyNoticeText.txt"]:
        (args.dest / Path(name).name).write_bytes(ar.extractfile("package/" + name).read())
    if args.node:
        with (args.dest / "lib.es5.d.ts").open("ab") as f:
            for lib in ("es2015.core", "es2015.promise", "es2015.symbol", "es2015.collection", "es2015.iterable",
                        "es2016.array.include", "es2018.asynciterable", "es2020.bigint"):
                f.write(b"\n" + ar.extractfile(f"package/lib/lib.{lib}.d.ts").read())
            f.write(b"\n" + (Path(__file__).parent.parent / "node/runtime.d.ts").read_bytes())
for name in ["driver.js", "service.js", "ui.d.ts"]:
    shutil.copyfile(Path(__file__).with_name(name), args.dest / name)
