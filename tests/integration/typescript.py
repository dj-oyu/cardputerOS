"""Run the real compiler on a disposable QEMU card, without networking."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile
from czlib import read_png

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
parser.add_argument("--editor", action="store_true")
parser.add_argument("--oxide", action="store_true")
args = parser.parse_args()
build = args.B
shots = build / "ts-shots"
shots.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=build) as tmp:
    card = Path(tmp) / "card.img"
    good = Path(tmp) / "demo.ts"
    bad = Path(tmp) / "error.ts"
    good.write_text('function first<T>(a: T[]): T {\n  return a[0];\n}\nconst n: number = first([42]);\n', encoding="utf-8")
    bad.write_text('const title: string = "日本語";\nconst count: number = title;\n', encoding="utf-8")
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                    "--no-firmware", "-B", build, "-o", card,
                    *([] if args.oxide else ["--extra", f"{build / 'tools/typescript'}=tools/typescript"]),
                    "--extra", f"{good}=demo.ts", "--extra", f"{bad}=error.ts"], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial tsc /sd/demo.ts /sd/demo.js\n",
        "wait JavaScript saved",
        r"serial tsc /sd/error.ts /sd/error.js\n; wait TS2322 2:7; sleep 0.4",
    ]
    if args.editor:
        steps += [
            r"serial app zcode\n; sleep 1; key o+ctrl; sleep 0.4; shot @picker.png",
            "key e; key ENTER; sleep 0.5; shot @opened.png; key ENTER+ctrl",
            "sleep 0.6; shot @checking.png; wait TypeScript check complete; sleep 0.4; shot @result.png",
            "key e+ctrl; sleep 0.4; shot @jump.png; key END; key SPACE; key s+ctrl; sleep 1; shot @edited.png",
        ]
    subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                    "--sd", card, "--timeout", "120", "--run",
                    "; ".join(steps).replace("@", str(shots) + "/")], check=True)
    def read(name):
        return subprocess.run(["mtype", "-i", f"{card}@@1048576", "::" + name], capture_output=True)
    data = read("demo.js")
    assert data.returncode == 0 and b"function first(a)" in data.stdout and b"n = first([42]);" in data.stdout, data
    assert read("error.js").returncode != 0
    if args.editor:
        # Confirm the underline is visible in the code, survives jumping and
        # disappears when an edit makes the diagnostic stale.
        def red(name):
            w, h, rows = read_png(shots / (name + ".png"))
            return sum(r > 220 and g < 130 and b < 130
                       for row in rows[13*h//170:100*h//170]
                       for r, g, b in zip(row[::3], row[1::3], row[2::3]))
        assert red("result") > red("opened") + 20
        assert red("jump") > red("edited") + 20
        assert read("error.ts").stdout == bad.read_bytes().replace(b"title;", b"title; ")
    print("Verified TS emit and semantic error")
