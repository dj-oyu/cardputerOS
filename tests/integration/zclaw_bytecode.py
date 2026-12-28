"""Verify first launch from the packaged caches. Requires CZ_OXIDE_METRICS."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import mkimage

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
parser.add_argument("--compare", action="store_true", help="also time CZC only and source only")
args = parser.parse_args()
build = args.B
skins = re.findall(r'X\(\w+,\s*(avatar_\w+),', Path("include/cz/zclaw.h").read_text(encoding="utf8"))
assert skins and len(set(skins)) == len(skins)
out = build / "avatar-startup"
out.mkdir(exist_ok=True)

with tempfile.TemporaryDirectory(dir=out) as tmp:
    card = Path(tmp) / "fresh.img"
    subprocess.run([sys.executable, "examples/zclaw/image.py", "-B", build, "--emu", "--no-firmware",
                    "--no-music", "--set", "power.dim_s=0", "--set", "power.sleep_s=0",
                    "-o", card], check=True)
    steps = ["wait boot complete", "sleep 1"]
    sizes = []
    for index, name in enumerate(skins):
        path = f"/zclaw/ui/{name}.js"
        czc = mkimage.sd_read(card, path + ".oxc")
        image = mkimage.sd_read(card, path + ".oxb")
        assert czc and image and image.startswith(czc[32:64] + b"OXBC"), name
        assert set(re.findall(rb"/zclaw/characters/(avatar_\w+)\.js", czc)) == {name.encode()}, name
        sizes.append((len(czc), len(image)))
        steps.extend([f"serial cfg set zclaw.skin {index}\\n", "sleep 0.4", "key TAB",
                      "waitnew first avatar frame", "sleep 0.4", f"shot {out}/MODE-{name}.png",
                      "key TAB", "waitnew app launcher started", "sleep 0.5"])
    print("mode,skin,mount_us,first_frame_ms,oxc_bytes,oxb_bytes", flush=True)
    for mode in (["both", "czc", "cold"] if args.compare else ["both"]):
        if mode != "both":
            for name in skins:
                mkimage.sd_remove(card, f"/zclaw/ui/{name}.js." + ("oxb" if mode == "czc" else "oxc"))
        log = out / (mode + ".log")
        with log.open("wb") as stream:
            subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                            "--sd", card, "--timeout", "60", "--run", "; ".join(steps).replace("MODE-", mode + "-")],
                           stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=450)
        text = log.read_text(errors="replace")
        scenes = re.split(r"\[\s*([\d.]+)\] I ui: app zclaw started", text)[1:]
        assert len(scenes) == 2 * len(skins) and "PANIC" not in text, log
        for name, (czc, image), start, scene in zip(skins, sizes, scenes[::2], scenes[1::2]):
            mount = re.search(r"jsapp: mount_us=(\d+).*?cache_hit=(\d+).*?image=(\d+)", scene)
            frame = re.search(r"\[\s*([\d.]+)\] I zclaw: first avatar frame", scene)
            assert mount and frame, (name, log)
            us, hit, loaded = map(int, mount.groups())
            assert hit == (mode != "cold") and loaded == (image - 32 if mode == "both" else 0), (name, mount.groups())
            ms = round((float(frame[1]) - float(start)) * 1000)
            print(f"{mode},{name},{us},{ms},{czc if hit else 0},{image if loaded else 0}", flush=True)
