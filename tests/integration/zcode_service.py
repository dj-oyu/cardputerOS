"""Exercise keyboard shortcuts against the on-card Language Service."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
parser.add_argument("--oxide",action="store_true")
args = parser.parse_args()
build = args.B
shots = build / "service-shots"
shots.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=build) as tmp:
    card = Path(tmp) / "card.img"
    seed = Path(tmp) / "point.ts"
    source = ('const point = { left: 1, right: 2 };\n'
              'point.left;\n'
              'const a: number = "bad";\n'
              'const b: string = 3;\n'
              'point')
    seed.write_text(source, encoding="utf-8")
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                    "--no-firmware", "-B", build, "-o", card,
                    "--extra", (f"{build}/gen/lib_tamago/probe.bin=probe.bin" if args.oxide
                                else f"{build / 'tools/typescript'}=tools/typescript"),
                    "--extra", f"{seed}=point.ts"], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial app zcode\n; sleep 0.8; key o+ctrl; sleep 0.4",
        "key p; key ENTER; sleep 0.4; key ENTER+ctrl; wait TypeScript check complete; sleep 0.5",
        "key F8; sleep 0.3; shot @first.png; key F8; sleep 0.3; shot @second.png",
        "key F8+shift; sleep 0.3; shot @previous.png",
        "key UP; key LEFT; key LEFT; key LEFT; key LEFT; key LEFT; key LEFT",
        "key h+ctrl; sleep 1; shot @hover.png; key ENTER; sleep 0.3",
        "key d+ctrl; sleep 1; shot @definition.png",
        "key r+ctrl; sleep 1; shot @references.png; key ESC; sleep 0.3",
        "key t+ctrl; sleep 0.3; type point; key ENTER; sleep 1; shot @symbols.png; key ENTER; sleep 0.3",
        "key DOWN; key DOWN; key DOWN; key DOWN; key END; type .; sleep 1; shot @auto.png",
        "type ri; sleep 1; key ESC; sleep 0.3; key SPACE+ctrl; sleep 1; shot @complete.png",
        "key ENTER; sleep 0.4; shot @accepted.png; key z+ctrl; sleep 0.3; shot @undo.png",
        "key y+ctrl; key s+ctrl; sleep 1; key HOME; sleep 1",
    ]
    if args.oxide:
        # Each zcode request launches a fresh worker. Wait for its completion
        # rather than assuming it finishes within the legacy one-second delay.
        for idx, step in enumerate(steps):
            for key in ("key h+ctrl", "key d+ctrl", "key r+ctrl", "key ENTER",
                        "type .", "type ri", "key SPACE+ctrl"):
                step = step.replace(key + "; sleep 1; ", key + "; waitnew TypeScript check complete; sleep 0.5; ")
            steps[idx] = step.replace("type ri;", "type r; waitnew TypeScript check complete; sleep 0.5; type i;")
    subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                    "--sd", card, "--timeout", "140" if args.oxide else "100", "--run",
                    "; ".join(steps).replace("@", str(shots) + "/")], check=True)
    actual = subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::point.ts"])
    assert actual == (source + ".right").encode(), actual
    assert (shots / "first.png").read_bytes() == (shots / "previous.png").read_bytes()
    assert (shots / "first.png").read_bytes() != (shots / "second.png").read_bytes()
    print("Verified diagnostics, completion, undo/redo and save")
