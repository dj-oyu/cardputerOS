"""Install a TSX preview, decline replacement and launch its SD entry."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

p = argparse.ArgumentParser()
p.add_argument("-B", type=Path, required=True)
args = p.parse_args()
b = args.B
shots = b / "install-shots"
shots.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=b) as tmp:
    card = Path(tmp) / "preview.img"
    entry = Path("examples/node/Counter.tsx")
    helper = Path(tmp) / "initial.ts"
    helper.write_text("export const initial: number = 3;")
    code = entry.read_text().replace("let count = 0;", "let count = initial;")
    entry = Path(tmp) / "Counter.tsx"
    entry.write_text('import {initial} from "./initial.ts";\n' + code)
    extra = ["--extra", f"{helper}=initial.ts"]
    legacy = Path(tmp) / "legacy.js"
    legacy.write_text("export default function App(){return UI.createElement(Text,null,'Legacy')}")
    extra.extend(["--extra", f"{legacy}=legacy.js"])
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", b, "-o", card,
                    "--extra", f"{entry}=Counter.tsx", *extra], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial app zcode\n; sleep 0.8",
        "key o+ctrl; sleep 0.5; key c; key ENTER; sleep 0.6; key F5; waitnew UI mounted; sleep 0.5",
        "shot @preview.png; key i; sleep 0.5; shot @confirm.png; key ENTER; waitnew App installed; sleep 2",
        "key i; sleep 0.4; shot @replace.png; key n; sleep 0.4; key HOME; sleep 1",
        "key END; sleep 0.5; shot @tile.png; key ENTER; waitnew UI mounted; sleep 0.5",
        "shot @standalone.png; key ENTER; sleep 0.4; shot @plus.png; key HOME; sleep 1",
        r"serial ps -p\n; sleep 0.5",
    ]
    steps.insert(-1, r"serial jsapp /sd/legacy.js\n; waitnew UI mounted; sleep 0.5; shot @legacy.png; key HOME; sleep 1")
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img",
                             "--sd", card, "--timeout", "80", "--run",
                             "; ".join(steps).replace("@", str(shots) + "/")], stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    print(result.stdout.decode(errors="replace"))
    result.check_returncode()
    assert b"jsapp" not in result.stdout.rsplit(b"PPID",1)[-1]
    assert result.stdout.count(b"App installed") == 1
    assert (shots / "standalone.png").read_bytes() != (shots / "plus.png").read_bytes()
    code = subprocess.check_output(["mtype","-i",f"{card}@@1048576","::apps/Counter/main.js"])
    assert b"createElement" in code
    assert b"initial = 3" in code and b"import " not in code
    assert subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::legacy.js"]) == legacy.read_bytes()
