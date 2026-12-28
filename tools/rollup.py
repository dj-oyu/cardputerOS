"""Prepare the optional SD bundler as data. Never import it on the host."""
import argparse
import hashlib
from pathlib import Path
import tarfile
import urllib.request

VERSION = "2.80.0"
SHA256 = "e5b5614931b69ae15881b6da35a250eef26c85011eb9e48b8e1a2cfe67e7bf25"


def prepare(build):
    build.mkdir(parents=True, exist_ok=True)
    archive = build / "rollup.tgz"
    if not archive.exists():
        url = f"https://registry.npmjs.org/rollup/-/rollup-{VERSION}.tgz"
        with urllib.request.urlopen(url, timeout=45) as response:
            data = response.read()
        if hashlib.sha256(data).hexdigest() != SHA256:
            raise ValueError("Unexpected Rollup download")
        archive.write_bytes(data)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != SHA256:
        raise ValueError(f"Unexpected Rollup archive: {archive}")
    dest = build / "bundle"
    dest.mkdir(exist_ok=True)
    with tarfile.open(archive) as package:
        for src, name in [("dist/es/rollup.browser.js", "rollup.mjs"), ("LICENSE.md", "LICENSE.md")]:
            (dest / name).write_bytes(package.extractfile("package/" + src).read())
    (dest / "bundle.mjs").write_bytes(Path(__file__).with_name("bundle.mjs").read_bytes())
    return dest


if __name__ == "__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("-B", type=Path, required=True)
    print(prepare(cli.parse_args().B))
