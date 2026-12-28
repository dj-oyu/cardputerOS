"""CZC settings, inference, draft invalidation and source coordinates in QEMU."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
b = parser.parse_args().B
shots = b / "inlay-shots"
shots.mkdir(exist_ok=True)
menu = "key m+ctrl; sleep 0.25; " + "key DOWN; " * 8 + "key ENTER; sleep 0.3; "
prefs = menu + "key DOWN; key ENTER; sleep 0.3; "
apply = "key ENTER; sleep 0.8; "
boot = r"wait boot complete; sleep 1; serial app zcode\n; sleep 0.8"
opened = "key o+ctrl; sleep 0.4; key x; key ENTER; sleep 0.8"
with tempfile.TemporaryDirectory(dir=b) as tmp:
    card = Path(tmp) / "editor.img"
    entry = Path(tmp) / "Xdemo.ts"
    entry.write_text("const rows = [1, 2];\nconst count = rows.length;\n"
                     "const n: number = 9;\nconst valid = count > 0;\n"
                     "const user = {id: n, valid};\n")
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", b, "-o", card, "--extra", f"{b}/gen/lib_tamago/probe.bin=probe.bin",
                    "--extra", f"{entry}=Xdemo.ts"], check=True)

    def run(steps):
        result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img",
                                 "--sd", card, "--timeout", "100", "--run",
                                 "; ".join(steps).replace("@", str(shots)+"/")],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        print(result.stdout.decode(errors="replace"))
        result.check_returncode()
        return result.stdout

    log = run([boot, opened, "key m+ctrl; sleep 0.3; " + "key DOWN; "*6 +
               "key ENTER; waitnew VM exit; sleep 0.5; key ESC; sleep 0.4; shot @off.png",
               menu + "shot @settings.png; key DOWN; key ENTER; sleep 0.3; shot @choices.png",
               "key DOWN; " + apply + "shot @inline.png",
               "key RIGHT; "*7 + "sleep 0.3; shot @name.png",
               "key RIGHT; "*5 + "sleep 0.3; shot @rhs.png",
               "key LEFT; "*5 + prefs + "key DOWN; " + apply + "shot @dots.png",
               "key SPACE; sleep 0.4; shot @dirty.png; key z+ctrl; sleep 0.8; shot @undo.png",
               prefs + "key DOWN; " + apply + "key LEFT; "*7 + "sleep 0.4; shot @end.png",
               "key DOWN; "*4 + "key RIGHT; "*7 + "sleep 0.4; shot @long.png"])
    assert b"CZC built" in log
    run([boot, opened, "shot @restored.png", prefs + "shot @current.png; key DOWN; " +
         apply + "shot @disabled.png"])
    assert (shots/"off.png").read_bytes() == (shots/"disabled.png").read_bytes()
    assert (shots/"end.png").read_bytes() == (shots/"restored.png").read_bytes()
    assert (shots/"dots.png").read_bytes() == (shots/"undo.png").read_bytes()
    assert len({(shots/(s+".png")).read_bytes() for s in ("off","inline","dots","end")}) == 4
    assert subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::Xdemo.ts"]) == entry.read_bytes()
