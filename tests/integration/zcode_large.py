"""Exercise the encoded size boundary on a disposable QEMU SD image."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
build = parser.parse_args().B
shots = build / "large-shots"
shots.mkdir(parents=True, exist_ok=True)
limit = 1024 * 1024
tail = b"\r\n" + "日本語\r\n".encode() * 80000 + b"\x60\x60\x60js\r\n" + b"# code\r\n" * 100 + b"needle"
original = b"\xef\xbb\xbf" + b"x" * (limit - len(tail) - 3) + tail

with tempfile.TemporaryDirectory(dir=build) as tmp:
    card = Path(tmp) / "test.img"
    seed = Path(tmp) / "seed.md"
    seed.write_bytes(original)
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                    "--no-firmware", "-B", build, "--extra", f"{seed}=zcode.md",
                    "-o", card], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial app zcode\n; sleep 2",
        "key END; sleep 0.5; type a; sleep 0.5; shot @limit.png",
        "key f+ctrl; sleep 0.3; type needle; key ENTER; sleep 0.6; shot @tail.png",
        "type target; key z+ctrl; key y+ctrl; key s+ctrl; sleep 3; shot @saved.png",
        r"key m+ctrl; key UP; key ENTER; sleep 0.6; serial app zcode\n; sleep 2",
        "key f+ctrl; sleep 0.3; type target; key ENTER; sleep 0.5; shot @reopen.png",
        "type edited; key s+ctrl; sleep 3; key ESC; sleep 0.5",
    ]
    subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                    "--sd", card, "--timeout", "60", "--run",
                    "; ".join(steps).replace("@", str(shots) + "/")], check=True)
    actual = subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::zcode.md"])
    assert actual == original[:-6] + b"edited", (len(actual), actual[-32:])
    # Opening an oversized file must never silently truncate it on Ctrl+S.
    seed.write_bytes(original + b"!")
    subprocess.run(["mcopy", "-o", "-i", f"{card}@@1048576", seed, "::zcode.md"], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial app zcode\n; sleep 2",
        f"shot {shots}/oversize.png; type abc; key s+ctrl; sleep 2; key ESC; sleep 0.5",
    ]
    subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                    "--sd", card, "--timeout", "30", "--run", "; ".join(steps)], check=True)
    actual = subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::zcode.md"])
    assert actual == original + b"!", (len(actual), actual[-32:])
    print("zcode: verified 1 MiB edit/save/reopen and oversized file protection")
