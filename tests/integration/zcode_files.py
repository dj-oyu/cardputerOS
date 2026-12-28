"""End-to-end file operations on an isolated emulator card."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
build = parser.parse_args().B
shots = build / "file-shots"
shots.mkdir(parents=True, exist_ok=True)

with tempfile.TemporaryDirectory(dir=build) as tmp:
    card = Path(tmp) / "test.img"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                    "--no-firmware", "-B", build, "-o", card], check=True)

    def fat(tool, *args):
        return subprocess.check_output([tool, "-i", f"{card}@@1048576", *args])

    original = "\ufeff# レビュー\r\n日本語 foo / foo\r\n".encode()
    seed = Path(tmp) / "note.md"
    seed.write_bytes(original)
    fat("mmd", "::notes")
    fat("mcopy", seed, "::notes/note.md")
    steps = [
        r"wait boot complete; sleep 1; serial app zcode\n; sleep 1",
        "key o+ctrl; sleep 0.5; shot @picker.png; key n; key ENTER; sleep 0.5",
        "shot @folder.png; key DOWN; key ENTER; sleep 0.5; shot @document.png",
        "key f+ctrl; sleep 0.2; type foo; key ENTER; key g+ctrl; sleep 0.4; shot @match.png",
        "type bar; key n+ctrl; sleep 0.3; shot @dirty.png; key s+ctrl; sleep 0.6",
        "key s+ctrl+shift; sleep 0.3; type copy; shot @name.png; key ENTER; sleep 0.5",
        "key n+ctrl; type hello; key s+ctrl; sleep 0.3; type copy; key ENTER; sleep 0.5",
        "shot @duplicate.png; key s+ctrl; sleep 0.3; type fresh; key ENTER; sleep 0.5",
        "shot @fresh.png; key o+ctrl; sleep 0.3; key ESC; sleep 0.3; key ESC; sleep 0.4",
    ]
    subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                    "--sd", card, "--timeout", "45", "--run",
                    "; ".join(steps).replace("@", str(shots) + "/")], check=True)
    expected = original.replace(b"foo / foo", b"foo / bar")
    for path, wanted in [("notes/note.md", expected), ("copy.md", expected), ("fresh.md", b"hello")]:
        actual = fat("mtype", "::" + path)
        assert actual == wanted, (path, actual)
    print("zcode: verified nested open, search, dirty guard, Save As, collision and BOM/CRLF")
