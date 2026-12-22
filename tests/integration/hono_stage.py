"""Stage only the ESM dependencies of Hono 4.12.15 from an unpacked package."""
import json
from pathlib import Path
import re
import shutil
import sys

vendor = Path(sys.argv[1]).resolve()
dest = Path(sys.argv[2])
meta = json.loads((vendor / "package.json").read_text())
assert (meta["name"], meta["version"]) == ("hono", "4.12.15")
seen = set()


def copy_module(src):
    src = src.resolve()
    if src in seen:
        return
    seen.add(src)
    target = dest / src.relative_to(vendor)
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(src, target)
    for spec in re.findall(r'^.*? from "(\.[^"]+\.js)";', src.read_text(encoding="utf8"), re.M):
        copy_module(src.parent / spec)


copy_module(vendor / "dist/index.js")
shutil.copyfile(vendor / "LICENSE", dest / "LICENSE")
shutil.copyfile(Path(__file__).with_name("hono_server.js"), dest / "main.js")
print(len(seen), "modules")
