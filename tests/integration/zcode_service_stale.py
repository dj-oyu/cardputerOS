"""Move the cursor and edit while a cold completion is still loading."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
build = parser.parse_args().B
shots = build / "service-shots"
shots.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=build) as tmp:
    card = Path(tmp) / "card.img"
    seed = Path(tmp) / "point.ts"
    source = 'const point = { left: 1 };\npoint.le'
    seed.write_text(source, encoding="utf-8")
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                    "--no-firmware", "-B", build, "-o", card,
                    "--extra", f"{build / 'tools/typescript'}=tools/typescript",
                    "--extra", f"{seed}=point.ts"], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial app zcode\n; sleep 0.8; key o+ctrl; sleep 0.4",
        "key p; key ENTER; sleep 0.4; key DOWN; key END; key SPACE+ctrl; sleep 0.4",
        "key UP; key END; type //edit; sleep 0.5; shot @during.png",
        "wait TypeScript check complete; sleep 0.5; shot @stale.png",
        "key ENTER; key s+ctrl; sleep 1; key HOME; sleep 1",
    ]
    subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                    "--sd", card, "--timeout", "100", "--run",
                    "; ".join(steps).replace("@", str(shots) + "/")], check=True)
    actual = subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::point.ts"])
    assert actual == source.replace(";\n", ";//edit\n\n").encode(), actual
    print("Verified stale completion discarded after move and edit")
