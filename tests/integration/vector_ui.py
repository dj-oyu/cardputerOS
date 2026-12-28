"""Compile actual TSX and compare the two vector front ends pixel for pixel."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

from czlib import read_png

parser = argparse.ArgumentParser()
parser.add_argument("-B", required=True, type=Path)
b = parser.parse_args().B
shots = b / "vector-shots"
shots.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=b) as tmp:
    card = Path(tmp) / "studio.img"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", b, "-o", card, "--extra", f"{b}/tools/typescript=tools/typescript",
                    "--extra", "lib/node/sd=tools/node", "--extra", "examples/node/Studio.tsx=Studio.tsx"], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial tsc /sd/Studio.tsx /sd/App.js\n; sleep 10",
        r"serial jsapp /sd/App.js\n; sleep 1; shot @view.png",
        "key RIGHT; key ENTER; sleep 0.4; shot @tune.png",
        "key DOWN; key DOWN; key DOWN; type hi; sleep 0.5; shot @input.png",
        "key DOWN; key ENTER; sleep 0.4; shot @toggle.png",
        "key DOWN; key RIGHT; sleep 0.4; shot @slider.png",
        "key DOWN; key RIGHT; key RIGHT; key ENTER; sleep 0.4; shot @log.png",
        "key DOWN; key DOWN; key ENTER; sleep 0.4; shot @scroll.png",
        "key UP; key UP; key ENTER; sleep 0.4; shot @info.png",
        "key DOWN; key ENTER; sleep 0.4; shot @modal.png; key ENTER; sleep 0.4; shot @back.png",
        "key HOME; sleep 1",
    ]
    log = subprocess.check_output([sys.executable,"tools/emu/czrun.py","-k",b/"kernel8.img",
                                   "--sd",card,"--timeout","60","--run",
                                   "; ".join(steps).replace("@",str(shots)+"/")],stderr=subprocess.STDOUT)
    print(log.decode(errors="replace"))
    assert b"UI mounted" in log and b"VM exit" in log
    w, _, rows = read_png(shots/"view.png")
    scale = w//320

    def tile(x):
        return [row[3*x*scale:3*(x+128)*scale] for row in rows[38*scale:102*scale]]

    assert tile(8) == tile(162) and len(set(tile(8))) > 20
    assert len({p.read_bytes() for p in (shots/(s+".png") for s in
                "view tune input toggle slider log scroll info modal".split())}) == 9
    assert (shots/"info.png").read_bytes() == (shots/"back.png").read_bytes()
    print("Vector and controls passed")
