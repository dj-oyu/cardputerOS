"""Build the pinned ZClaw + Maps trial in a fresh Linux tree. No flashing."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import shutil

ROOT = Path(__file__).resolve().parents[1]
REPO = "dj-oyu/cardputerOS"
SUB = "third_party/quickjs-oxide"
FLAGS = ("CZ_ZCODE CZ_CZGITFS CZ_ZCLAW CZ_IME_SKK CZ_MAP_SD_TRIAL CZ_MAP_BENCH "
         "CZ_MAP_DMA_PROBE CZ_V3D_STALL_BENCH CZ_CLOCK_BENCH").split()
CACHE = {
    "toolchain.tar": "b9765f2131770f120ab2fc50aca53100b1ab215067ad42ce4736340ca9a50d3b",
    "deps.tar": "5b58f1d9d86ad0f304c06b27b82e6fb993aa32deabc90652be9d9206cc55f6ef",
}


def git(repo, *args):
    return subprocess.check_output(["git", "-c", "core.autocrlf=false", "-C", str(repo),
                                    *args], text=True).strip()


def digest(path):
    with path.open("rb") as f:
        h = hashlib.sha256()
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
        return h.hexdigest()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--maps", type=Path, required=True, help="cardputer-maps checkout")
    p.add_argument("--os-ref", default="HEAD")
    p.add_argument("--maps-ref", default="HEAD")
    p.add_argument("--inputs", type=Path, default=ROOT/"build/zmap-inputs")
    p.add_argument("--packs", type=Path, default=ROOT/"build/g6")
    p.add_argument("--name", required=True, help="new directory under build/zmap/")
    args = p.parse_args()
    if not args.name.replace("-", "").replace("_", "").isalnum():
        p.error("use letters, numbers, - and _ only")
    os_id = git(ROOT, "rev-parse", "--verify", args.os_ref+"^{commit}")
    maps_id = git(args.maps, "rev-parse", "--verify", args.maps_ref+"^{commit}")
    entry = git(ROOT, "ls-tree", os_id, SUB).split()
    if entry[:2] != ["160000", "commit"]:
        p.error("OS revision has no Oxide gitlink")
    pin = entry[2]
    oxide = ROOT/SUB
    if (git(oxide, "rev-parse", "HEAD") != pin or
            git(oxide, "status", "--porcelain", "--untracked-files=all")):
        p.error(f"expected clean {SUB} at {pin}; check git submodule status")
    for name, sha in CACHE.items():
        if digest(args.inputs/name) != sha:
            p.error(f"wrong offline input: {name}")
    out = ROOT/"build/zmap"/args.name
    out.mkdir(parents=True, exist_ok=False)
    for path, rev, archive, files in [(ROOT, os_id, "os.tar", []),
                                       (oxide, pin, "oxide.tar", []),
                                       (args.maps, maps_id, "maps.tar",
                                        ["apps/maps", "tools/maps"])]:
        git(path, "archive", "--format=tar", "-o", str(out/archive), rev, *files)
    meta = dict(os=os_id, maps=maps_id, oxide=pin, update_repo=REPO,
                flags=FLAGS, inputs=CACHE, packs={})
    for pack in ("full", "packed"):
        (out/pack).mkdir()
        for name in ("map.idx", "trip.bin", "bounds.bin", "d0000.bin"):
            dest = out/pack/name
            shutil.copyfile(args.packs/pack/"sd"/name, dest)
            meta["packs"][pack+"/"+name] = digest(dest)
    # Paths passed to Linux are relative to the OS checkout, also under WSL.
    cache = args.inputs.resolve().relative_to(ROOT)
    cmd = ["wsl.exe", "--exec", "bash"] if os.name == "nt" else ["bash"]
    script = r"""set -euo pipefail
export PATH="${CARGO_HOME:-$HOME/.cargo}/bin:$PATH"
target=$(rustc --print target-libdir --target aarch64-unknown-none)
compgen -G "$target/libcore-*.rlib" >/dev/null || { echo "Missing aarch64-unknown-none in $target" >&2; exit 1; }
out="$PWD/$1"
{ rustc --version; cargo --version; aarch64-linux-gnu-gcc --version; } > "$out/toolchain.txt"
cache="$PWD/$2"
work=$(mktemp -d /tmp/cz-zmap.XXXXXXXX)
trap 'if [[ "$work" == /tmp/cz-zmap.???????? ]]; then rm -rf -- "$work"; fi' EXIT
cd "$work"
tar xf "$out/os.tar"
tar xf "$out/oxide.tar" -C third_party/quickjs-oxide
mkdir -p build/source
tar xf "$out/maps.tar" -C build/source
cp -R build/source/apps/maps apps/
tar xf "$cache/deps.tar" -C build
tar xf "$cache/toolchain.tar" -C build
export TAMAGO="$work/build/tamago-go/bin/go"
export CROSS=aarch64-linux-gnu- CARGO_NET_OFFLINE=true GOPROXY=off GOMAXPROCS=4 CARGO_BUILD_JOBS=4
export CZ_UPDATE_REPO="$3"
shift 3
python3 -B build/source/tools/maps/trial/manifest.py "$out/packed" --paired "$out/full" > apps/maps/tokyo_manifest.h
cp apps/maps/tokyo_manifest.h "$out/"
timeout 720 python3 -u tools/build.py --strict -B build/zmap -j4 "$@" 2>&1 | tee "$out/build.log"
cd build/zmap
aarch64-linux-gnu-nm kernel8.elf > "$out/symbols.txt"
for symbol in cz_zclaw_home home_panel_init maps_main tokyo_bench sd_stream_retain; do
    grep -q " $symbol$" "$out/symbols.txt"
done
mkdir -p "$out/gen/lib_tamago"
cp kernel8.{img,elf,buildid,map} "$out/"
cp gen/lib_tamago/probe.bin "$out/gen/lib_tamago/"
"""
    sh = out/"build.sh"
    sh.write_bytes(script.encode())
    rel = out.relative_to(ROOT).as_posix()
    subprocess.run(cmd+[rel+"/build.sh", rel, cache.as_posix(), REPO,
                        *["-D"+f for f in FLAGS]], cwd=ROOT, check=True)
    marker = b"CZUPDREPO="
    for name in ("kernel8.img", "kernel8.elf"):
        raw = (out/name).read_bytes()
        if raw.count(marker) != 1 or not raw.split(marker)[1].startswith(REPO.encode()+b"\0"):
            raise ValueError(f"missing or wrong update repository in {name}")
    package = out/"zmap.czu"
    subprocess.run([sys.executable, "-B", "tools/mkupdate.py", "-k", str(out/"kernel8.img"),
                    "-o", str(package)], cwd=ROOT, check=True)
    subprocess.run([sys.executable, "-B", "tools/mkupdate.py", "--info", str(package)],
                   cwd=ROOT, check=True)
    meta["build"] = (out/"kernel8.buildid").read_text().strip()
    meta["outputs"] = {n: digest(out/n) for n in ("kernel8.img","gen/lib_tamago/probe.bin","zmap.czu")}
    (out/"profile.json").write_text(json.dumps(meta, indent=2)+"\n")
    print(f"Verified {package} ({meta['build']}, {REPO}, Oxide {pin})")


if __name__ == "__main__":
    main()

