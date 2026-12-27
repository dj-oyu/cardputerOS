"""Build avatar caches with the target kernel, without booting the user's SD."""
import argparse
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import mkimage

UI = "zclaw/ui/"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def prepare(build, kernel, sources, entries, folder):
    with tempfile.TemporaryDirectory(dir=folder) as tmp:
        card = Path(tmp) / "compile.img"
        args = [sys.executable, "tools/mkimage.py", "--emu", "-B", build, "-k", kernel,
                "--no-music", "--no-apps", "--no-firmware", "--set", "power.sleep_s=0",
                "--set", "power.dim_s=0", "-o", card]
        for dst, src in sources.items():
            args.extend(["--extra", f"{src}={dst}"])
        subprocess.run(args, check=True)
        steps = ["wait boot complete", "sleep 1"]
        for entry in entries:
            steps.extend([f"serial node --prepare-bytecode /sd/{entry}\\n",
                          f"waitnew oxide prepared /sd/{entry}.oxb", "sleep 0.3"])
        subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", kernel, "--sd", card,
                        "--timeout", "90", "--run", "; ".join(steps)],
                       check=True, timeout=100 * (len(entries) + 1))
        for entry in entries:
            czc = mkimage.sd_read(card, "/" + entry + ".oxc")
            image = mkimage.sd_read(card, "/" + entry + ".oxb")
            if not (czc and czc.startswith(b"CZC1") and image and image.startswith(czc[32:64] + b"OXBC")):
                raise RuntimeError(f"Missing or mismatched Oxide cache for {entry}")
            yield entry, (czc, image)


def caches(build, files, flags):
    options = argparse.ArgumentParser(add_help=False, allow_abbrev=False)
    options.add_argument("-k", "--kernel", type=Path, default=build / "kernel8.img")
    options.add_argument("--extra", action="append", default=[])
    args, _ = options.parse_known_args(files + flags)
    args.oxide_tool = None
    # Only stage UI code. Keep user settings, credentials and unrelated extras off this SD.
    # chat_ui imports config() from inference.mjs for the idle HUD.
    shared = {"zclaw/chat_ui.js", "zclaw/inference.mjs"}
    sources = {dst: Path(src) for src, dst in mkimage.extra_files(args)
               if dst in shared or (dst.endswith(".js") and
               dst.startswith((UI, "zclaw/shared/", "zclaw/characters/")))}
    common = hashlib.sha256(args.kernel.read_bytes())
    for dst, src in sorted(sources.items()):
        if dst in shared or dst.startswith("zclaw/shared/"):
            common.update(dst.encode() + b"\0" + digest(src).encode())
    folder = build / "zclaw-bytecode"
    folder.mkdir(exist_ok=True)
    outputs, pending = [], {}
    for entry in sorted(sources):
        if not entry.startswith(UI):
            continue
        name = Path(entry).name
        if not name.startswith("avatar_") or not name[:-3].isascii() or not name[:-3].isidentifier() or entry != UI + name:
            raise ValueError(f"Unexpected ZClaw entry: {entry}")
        key = common.copy()
        key.update(name.encode() + digest(sources[entry]).encode() +
                   digest(sources["zclaw/characters/" + name]).encode())
        paths = [folder / (name + suffix) for suffix in (".oxc", ".oxb")]
        stamp = folder / (name + ".sha256")
        for path in paths:
            outputs.extend(["--extra", f"{path}={UI}{path.name}"])
        if not (stamp.is_file() and all(p.is_file() for p in paths) and
                stamp.read_text().split() == [key.hexdigest(), *map(digest, paths)]):
            pending[entry] = (paths, stamp, key.hexdigest())
    if not outputs:
        raise RuntimeError("No ZClaw avatars found")
    print(f"ZClaw bytecode: {len(pending)} to build, {len(outputs)//4 - len(pending)} reused", flush=True)
    if pending:
        for entry, pair in prepare(build, args.kernel, sources, pending, folder):
            paths, stamp, key = pending[entry]
            for path, data in zip(paths, pair):
                path.write_bytes(data)
            stamp.write_text(" ".join([key, *map(digest, paths)]) + "\n")
    return outputs
