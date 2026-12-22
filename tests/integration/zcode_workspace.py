"""Navigate relative imports on a disposable SD without losing unsaved edits."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
build = parser.parse_args().B
shots = build / "workspace-shots"
shots.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=build) as tmp:
    card = Path(tmp) / "card.img"
    main = Path(tmp) / "app.ts"
    lib = Path(tmp) / "math.ts"
    main.write_bytes(b'import { add } from "./math";\nadd(1);\n')
    lib.write_bytes('\ufeff// 日本😀\r\nexport function add(n: number) {\r\n  return n + 1;\r\n}\r\n'.encode())
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                    "--no-firmware", "-B", build, "-o", card,
                    "--extra", f"{build / 'tools/typescript'}=tools/typescript",
                    "--extra", f"{main}=app.ts", "--extra", f"{lib}=math.ts"], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial app zcode\n; sleep 0.8; key o+ctrl; sleep 0.4",
        "key a; key ENTER; sleep 0.5; key DOWN; key ENTER+ctrl; wait TypeScript check complete",
        "sleep 0.5; shot @checked.png; key r+ctrl; sleep 1; shot @references.png; key ESC",
        "key SPACE; key d+ctrl; sleep 1; shot @guard.png; key s+ctrl; sleep 1",
        "key d+ctrl; sleep 1; shot @definition.png; type X; key s+ctrl; sleep 1; key HOME; sleep 1",
    ]
    subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                    "--sd", card, "--timeout", "100", "--run",
                    "; ".join(steps).replace("@", str(shots) + "/")], check=True)
    for path, expected in [(main, main.read_bytes().replace(b"\nadd", b"\n add")),
                           (lib, lib.read_bytes().replace(b"function add", b"function Xadd"))]:
        actual = subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::" + path.name])
        assert actual == expected, (path.name, actual)
    print("Verified cross-file jump, unsaved edit guard and UTF-16 mapping on BOM/CRLF")
