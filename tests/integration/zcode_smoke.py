"""Exercise the opt-in editor using a fresh virtual FAT card and headless QEMU."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
build = parser.parse_args().B
screens = build / "editor-shots"
screens.mkdir(parents=True, exist_ok=True)


def tool(name, *args):
    subprocess.run([sys.executable, "tools/" + name + ".py", *args], check=True)


with tempfile.TemporaryDirectory(dir=build) as tmp:
    image = Path(tmp) / "test.img"
    tool("mkimage", "--emu", "--no-firmware", "--no-music", "-B", build, "-o", image)
    steps = [
        r"wait boot complete; sleep 1; serial app zcode\n; sleep 1",
        "shot @preview.png; key ENTER+ctrl; key DOWN; sleep 0.3; shot @checked.png",
        "key z+ctrl; key v+ctrl+shift; sleep 0.3; shot @source.png",
        "key END; type xyz; key z+ctrl; type abc; key s+ctrl; sleep 0.6; shot @saved.png",
        "type def; key z+ctrl; sleep 0.3; shot @undo-saved.png",
        r"key m+ctrl; key UP; key ENTER; sleep 0.6; serial app zcode\n; sleep 0.7; shot @reopened.png",
        "key END; key LEFT+shift; key LEFT+shift; sleep 0.3; shot @selection.png",
        "key c+ctrl; key END; key v+ctrl; key b+alt; type xy; key HOME; sleep 0.7",
        r"serial app zcode\n; sleep 0.8; shot @draft.png; key s+ctrl; sleep 0.7",
        "shot @edited.png; key ESC; sleep 0.5",
    ]
    tool("emu/czrun", "-k", build / "kernel8.img", "--sd", image, "--timeout", "40",
         "--run", "; ".join(steps).replace("@", str(screens) + "/"))
    data = subprocess.check_output(["mtype", "-i", f"{image}@@1048576", "::zcode.md"]).decode()
    assert data.startswith("# 買い物と作業メモメモ**xy**\n"), data
    assert "- [ ] ケースを **3D 印刷** するabc\n" in data, data
    assert data.endswith("ui.font(12)\n"+chr(96)*3), data
    print("zcode: checked UTF-8, undo, clipboard, inline bold, save and reopen")
