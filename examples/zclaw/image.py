"""Package the ZClaw firmware SD without copying local credentials."""
import argparse
from pathlib import Path
import subprocess
import sys


def extras(build):
    root = Path("examples/zclaw")
    art = root / "avatar"
    files = [f"{art}/layers/avatar_rabbit.rig=layers/avatar_rabbit.rig", f"{art}/layers/avatar_rabbit.parts=layers/avatar_rabbit.parts", "lib/typescript/ui.d.ts=zclaw/ui.d.ts",
             f"{art}/shared=zclaw/shared", f"{art}/sketch/spring.c=zclaw/spring.c"]
    for shader in ("avatar_cat.glsl", "steam.glsl"):
        files.append(f"{art}/sketch/{shader}=zclaw/{shader}")
    for mask in (0, 1, 2, 5, 9):
        files.append(f"{art}/layers/avatar_cat-{mask}.mesh=layers/avatar_cat-{mask}.mesh")
    for entry in sorted((root / "ui").glob("avatar_*.js")):
        skin = entry.stem
        files.append(f"{entry}=zclaw/ui/{entry.name}")
        files.append(f"{art}/characters/{skin}.js=zclaw/characters/{skin}.js")
    for name in ["chat_ui.js", "home.bin", "inference.mjs", "connect.mjs", "agent.mjs", "progress.mjs", "observation.mjs", "sketch.mjs", "gl.mjs", "chat.mjs", "make.mjs", "demo.json", "studio.json", "motion.json"]:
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
    parser.add_argument("--ca", type=Path, help="PEM roots for node in place of the system's list")
    parser.add_argument("--dictionary", type=Path, help="local SKK pack, not for redistribution")
    parser.add_argument("--avatar_rabbit-study", metavar="CLIP", help="include a baked avatar_rabbit motion study")
    parser.add_argument("--avatar_rabbit-side", action="store_true", help="use the oblique avatar_rabbit projection")
    parser.add_argument("--no-precompile", action="store_true", help="leave avatar compilation to first launch")
    args, flags = parser.parse_known_args()
    if args.avatar_rabbit_side and not args.avatar_rabbit_study:
        parser.error("--avatar_rabbit-side requires --avatar_rabbit-study")
    if args.avatar_rabbit_study:
        stage = args.B / "avatar_rabbit-study" / ("side" if args.avatar_rabbit_side else "front")
        subprocess.run([sys.executable, "-B", "tools/avatars/avatar_rabbit/bake.py",
                        args.avatar_rabbit_study, stage, *(["--side"] if args.avatar_rabbit_side else [])], check=True)
        for name in ("motion.rig", "outfit.js", "preview.js"):
            flags.extend(["--extra", f"{stage}/{name}=zclaw/avatar_rabbit/{name}"])
    if args.dictionary:
        flags.extend(["--extra", f"{args.dictionary}=zcode.skk"])
    if args.ca:
        flags.extend(["--extra", f"{args.ca}=tools/node/ca.pem"])
    files = extras(args.B)
    if not args.no_precompile:
        from precompile import caches
        files.extend(caches(args.B, files, flags))
    subprocess.run([sys.executable, "tools/mkimage.py", "-B", str(args.B),
                    *files, *flags], check=True)
