"""Fetch pinned parser modules as data. Do not run upstream generators/tests."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
MOD = ROOT / "lib/tamago"
CACHE = ROOT / "build/tsgo-deps"
# Raw Go proxy archives, in addition to Go's canonical h1 module hashes.
ARCHIVES = {
    "github.com/microsoft/typescript-go": "ec945ce0f3e56c869b61a0fb47ea15c25625239e974d6d5a9b41d45ea1c7eab0",
    "github.com/go-json-experiment/json": "54e45770eb951a295e9c4613e8ab8dba929fe0e2b404a07d1f63447a895f750a",
    "github.com/zeebo/xxh3": "0cd36657902317f81f3d31b217ebaca6f98dfb665f1af611d1db0904a689bcd1",
    "golang.org/x/text": "be98266212ac63cdc78631ae0ff8f783e0f5e47d9b6094c11ffebe43fd0424b3",
    "golang.org/x/sync": "ee65459023de7f24836f6e2123144b5329bd0a4d05a87c3c448509378e2e6be7",
}


def modules():
    pins = {}
    for line in (MOD / "tsgo.sum").read_text().splitlines():
        name, version, digest = line.split()
        if not version.endswith("/go.mod"):
            pins[name] = (version, digest)
    if pins.keys() != ARCHIVES.keys():
        raise SystemExit("Update the tsgo archive checksums")
    return pins


def check(out):
    licenses = out / "licenses"
    licenses.mkdir(parents=True, exist_ok=True)
    for name, (version, _) in modules().items():
        archive = CACHE / "cache/download" / name / "@v" / (version + ".zip")
        if not archive.is_file() or hashlib.sha256(archive.read_bytes()).hexdigest() != ARCHIVES[name]:
            raise SystemExit(f"Missing or invalid {name}. Run python3 tools/tsgo_deps.py first")
        for file in ["LICENSE", "NOTICE.txt"] if name == "github.com/microsoft/typescript-go" else ["LICENSE"]:
            shutil.copyfile(CACHE / f"{name}@{version}" / file, licenses / (name.replace("/", "-")+"-"+file))


if __name__ == "__main__":
    env = dict(os.environ, GOMODCACHE=str(CACHE), GOPROXY="https://proxy.golang.org",
               GOFLAGS="", GOWORK="off", GOTOOLCHAIN="local")
    for name, (version, digest) in modules().items():
        data = subprocess.check_output([env["TAMAGO"], "mod", "download", "-json",
                                        "-modfile=tsgo.mod", f"{name}@{version}"], cwd=MOD, env=env)
        if json.loads(data)["Sum"] != digest:
            raise SystemExit(f"Module checksum mismatch: {name}")
        print(name, version)
    check(CACHE)
