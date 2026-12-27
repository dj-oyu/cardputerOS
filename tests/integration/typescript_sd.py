"""Boot the same kernel without the compiler and verify clean failure."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
build = parser.parse_args().B

with tempfile.TemporaryDirectory(dir=build) as tmp:
    card = Path(tmp) / "test.img"
    source = Path(tmp) / "demo.ts"
    source.write_text("const n: number = 2;\n", encoding="utf-8")
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                    "--no-firmware", "-B", build, "-o", card,
                    "--extra", f"{source}=demo.ts"], check=True)
    subprocess.run(["mdel", "-i", f"{card}@@1048576", "::oxide/probe-a.bin"], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial tsc /sd/demo.ts /sd/demo.js\n",
        r"wait esbuild unavailable; serial cat /sd/demo.ts\n; wait const n: number",
    ]
    subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                    "--sd", card, "--timeout", "20", "--run", "; ".join(steps)], check=True)
    assert subprocess.run(["mtype", "-i", f"{card}@@1048576", "::demo.js"],
                          capture_output=True).returncode != 0
    print("Verified missing SD tools leave the shell usable and create no output")
