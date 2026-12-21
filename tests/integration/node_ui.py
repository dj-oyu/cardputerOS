"""Run a TSX app in the real guest and compare its offscreen frames."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
b = parser.parse_args().B
shots = b / "ui-shots"
shots.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=b) as tmp:
    card = Path(tmp) / "ui.img"
    loop = Path(tmp) / "loop.js"
    loop.write_text("export default function App(){while(true){}}")
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", b, "-o", card, "--extra", f"{b}/tools/typescript=tools/typescript",
                    "--extra", "lib/node/sd=tools/node", "--extra", "examples/node/Counter.tsx=Counter.tsx",
                    "--extra", f"{loop}=loop.js"], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial tsc /sd/Counter.tsx /sd/App.js\n; wait JavaScript saved",
        r"sleep 0.3; serial jsapp /sd/App.js\n; sleep 2; serial ps -p\n; waitnew run\s+1\s+.*jsapp",
        "shot @zero.png; key ENTER; sleep 0.5; shot @one.png; key RIGHT; sleep 0.4; shot @focus.png",
        "key ENTER; sleep 0.5; shot @reset.png; key ESC; sleep 0.6",
        r"serial jsapp /sd/loop.js\n; sleep 7; shot @limit.png; key HOME; sleep 0.8; serial ps -p\n; sleep 0.5",
    ]
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img",
                             "--sd", card, "--timeout", "50", "--run",
                             "; ".join(steps).replace("@", str(shots) + "/")], stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    print(result.stdout.decode(errors="replace"))
    result.check_returncode()
    assert b"jsapp" not in result.stdout.rsplit(b"PPID",1)[-1]
    zero, one, focus, reset = [(shots / (name + ".png")).read_bytes()
                               for name in ("zero","one","focus","reset")]
    assert len({zero,one,focus}) == 3 and zero == reset
    print("TSX mount, click, focus, reset and shutdown passed")
