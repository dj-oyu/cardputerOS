"""Package the ZClaw firmware SD without copying local credentials."""
import argparse
from pathlib import Path
import subprocess
import sys


def extras(build):
    root = Path("examples/zclaw")
    art = root / "avatar"
    files = ["lib/typescript/ui.d.ts=zclaw/ui.d.ts", f"{build}/apps/czgit.app=apps/czgit.app",
             f"{art}/shared=zclaw/shared", f"{art}/sketch/spring.c=zclaw/spring.c"]
    for skin in "B1 A2 A3 B3 C1 C4 D3".split():
        files.append(f"{art}/characters/{skin}.js=zclaw/characters/{skin}.js")
    for name in ["Sora.js", "home.bin", "inference.mjs", "connect.mjs", "agent.mjs", "progress.mjs", "sketch.mjs", "gl.mjs", "chat.mjs", "make.mjs", "demo.json", "studio.json", "motion.json"]:
        files.append(f"{root}/{name}=zclaw/{name}")
    for part in ("skin eye jacket smile goggles temple back bangs lock "
                 "ear fox paw forearm dome tentacle floppy shirt flame "
                 "campRidge campPines campCabin campFir campLogs campGround").split():
        files.append(f"{art}/layers/{part}.spr=layers/{part}.spr")
    if (build / "hono/dist/index.js").is_file():
        files.extend([f"{build}/hono/dist=hono/dist", f"{build}/hono/LICENSE=hono/LICENSE"])
    return [arg for item in files for arg in ("--extra", item)]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("-B", type=Path, required=True)
    parser.add_argument("--ca", type=Path, help="CA roots from lib/node/ca.py: without them no HTTPS server can be reached")
    parser.add_argument("--dictionary", type=Path, help="local SKK pack, not for redistribution")
    args, flags = parser.parse_known_args()
    if args.dictionary:
        flags.extend(["--extra", f"{args.dictionary}=zcode.skk"])
    if args.ca:
        flags.extend(["--extra", f"{args.ca}=tools/node/ca.pem"])
    subprocess.run([sys.executable, "tools/mkimage.py", "-B", str(args.B),
                    *extras(args.B), *flags], check=True)
