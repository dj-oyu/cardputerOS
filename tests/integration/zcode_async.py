"""Run with ZCODE_TEST_SLOW_SAVE=1 in a separate emulator build."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

from czlib import read_png

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
build = parser.parse_args().B
shots = build / "async-shots"
shots.mkdir(parents=True, exist_ok=True)


def region(name, top, bottom):
    _, h, rows = read_png(shots / (name + ".png"))
    return rows[top*h//170:bottom*h//170]


with tempfile.TemporaryDirectory(dir=build) as tmp:
    card = Path(tmp) / "test.img"
    seed = Path(tmp) / "seed.md"
    seed.write_bytes(b"start")
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                    "--no-firmware", "-B", build, "--extra", f"{seed}=zcode.md",
                    "-o", card], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial app zcode\n; sleep 1",
        "key END; type a; sleep 0.2; shot @before.png; key s+ctrl; type b; sleep 0.2",
        "shot @during.png; sleep 1.8; shot @done.png; key z+ctrl; sleep 0.2; shot @undo.png",
        "key y+ctrl; key s+ctrl+shift; sleep 0.3; type next; key ENTER; sleep 0.1",
        "type c; key s+ctrl; type d; key s+ctrl; type e; key n+ctrl; sleep 0.2; shot @busy.png",
        "key HOME; sleep 3.6",
        r"serial app zcode\n; sleep 0.5; shot @resume.png",
        "key s+ctrl+shift; sleep 0.3; type final; key ENTER; sleep 2; shot @clean.png",
        # A failed Save As must retain the old path and changed state.
        "type f; key s+ctrl+shift; sleep 0.3; type next; key ENTER; type g; key s+ctrl",
        "sleep 2; shot @collision.png; key s+ctrl; sleep 2; shot @retry.png; key ESC; sleep 0.5",
    ]
    subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                    "--sd", card, "--timeout", "55", "--run",
                    "; ".join(steps).replace("@", str(shots) + "/")], check=True)
    # Input must have reached the screen before the delayed write completes.
    assert region("before", 13, 157) != region("during", 13, 157)
    assert region("during", 13, 157) == region("done", 13, 157)
    assert region("during", 157, 170) != region("done", 157, 170)
    assert region("during", 0, 13) == region("done", 0, 13)
    assert region("before", 13, 157) == region("undo", 13, 157)
    assert region("done", 0, 13) != region("undo", 0, 13)
    assert region("busy", 13, 157) == region("resume", 13, 157)
    assert region("clean", 0, 13) != region("collision", 0, 13)
    assert region("clean", 0, 13) == region("retry", 0, 13)
    for name, expected in [("zcode", b"starta"), ("next", b"startabcd"), ("final", b"startabcdefg")]:
        actual = subprocess.check_output(["mtype", "-i", f"{card}@@1048576", f"::{name}.md"])
        assert actual == expected, (name, actual)
    print("zcode: verified live edits, completion wakeup, undo, queued saves, HOME and collision recovery")
