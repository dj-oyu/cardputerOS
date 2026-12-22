"""Check conversion, cancellation, draft and text persistence on a virtual card."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
parser.add_argument("--dictionary", type=Path, help="optional local pack with にほんご → 日本語")
args = parser.parse_args()
build = args.B
shots = build / "ime-shots"
shots.mkdir(parents=True, exist_ok=True)


def run(script, *argv):
    subprocess.run([sys.executable, script, *argv], check=True)


with tempfile.TemporaryDirectory(dir=build) as tmp:
    image = Path(tmp) / "test.img"
    dictionary = args.dictionary
    if dictionary is None:
        source = Path(tmp) / "source"
        source.write_bytes(";; okuri-nasi entries.\nにほんご /日本語/\n".encode("euc_jp"))
        dictionary = Path(tmp) / "zcode.skk"
        run("apps/zcode/skk_pack.py", source, dictionary)
    run("tools/mkimage.py", "--emu", "--no-firmware", "--no-music", "-B", build,
        "--extra", f"{dictionary}=zcode.skk", "-o", image)
    steps = [
        r"wait boot complete; sleep 1; serial app zcode\n; sleep 1; key n+ctrl",
        "key j+ctrl; type Nihongo; sleep 0.3; shot @reading.png",
        "key SPACE; sleep 1; shot @candidate.png; key ENTER; key z+ctrl; key y+ctrl",
        "type no; type Kaki; key ESC; type qtesutoq; sleep 0.4; shot @text.png",
        "key HOME; sleep 0.6; serial app zcode\\n; sleep 0.6",
        "key l; key s+ctrl; sleep 0.3; type ime; key ENTER; sleep 0.6; shot @saved.png",
        "key ESC; sleep 0.5",
    ]
    run("tools/emu/czrun.py", "-k", build / "kernel8.img", "--sd", image, "--timeout", "40",
        "--run", "; ".join(steps).replace("@", str(shots)+"/"))
    data = subprocess.check_output(["mtype", "-i", f"{image}@@1048576", "::ime.md"]).decode()
    assert data == "日本語のテスト", repr(data)
    print("zcode: confirmed Japanese composition, cancellation, HOME and save")
