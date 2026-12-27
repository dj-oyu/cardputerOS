"""Exercise CZC through the editor menu, TS service and SD, on QEMU only."""
import argparse
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
b = parser.parse_args().B
shots = b / "czc-shots"
shots.mkdir(exist_ok=True)
menu = "key m+ctrl; sleep 0.3; " + "key DOWN; " * 6
build = menu + "key ENTER; "
back = "key ESC; sleep 0.4"
query = "waitnew TypeScript check complete; sleep 0.4; shot @"
with tempfile.TemporaryDirectory(dir=b) as tmp:
    card = Path(tmp) / "editor.img"
    entry = Path(tmp) / "Xcalc.ts"
    entry.write_text('square(3);\nimport {seed} from "./seed.js";\n'
                     'export function square(x: number) {\n  return x * x + seed;\n}\n')
    with entry.open("a") as f:
        f.write('import type {Kind} from "./kind";\nexport declare const tag: Kind;\n')
    decl, changed = Path(tmp)/"kind.d.ts", Path(tmp)/"next.d.ts"
    decl.write_text("export type Kind = number;")
    changed.write_text("export type Kind = string;")
    assert decl.stat().st_size == changed.stat().st_size
    dep = Path(tmp) / "seed.js"
    dep.write_text("export const seed = 3;")
    new = Path(tmp) / "new.js"
    new.write_text("export const seed = 4;")
    invalid = Path(tmp) / "Wrong.ts"
    invalid.write_text('export const value: number = "bad";')
    extra = ["examples/node/Counter.tsx=Counter.tsx", f"{invalid}=Wrong.ts",
             f"{entry}=Xcalc.ts",
             f"{dep}=seed.js", f"{new}=new.js", f"{decl}=kind.d.ts", f"{changed}=next.d.ts"]
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", b, "-o", card, *(x for file in extra for x in ("--extra", file))], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial app zcode\n; sleep 0.8",
        "key o+ctrl; sleep 0.4; key x; key ENTER; sleep 0.6; shot @opened.png",
        menu + "sleep 0.3; shot @menu.png; key ENTER; waitnew VM exit; sleep 0.5; shot @built.png",
        back, r"serial mv /sd/oxide/probe-a.bin /sd/off.bin\n; sleep 0.4",
        build + "waitnew VM exit; sleep 0.4; shot @hit.png", back,
        "key h+ctrl; " + query + "type.png; key ESC; sleep 0.4",
        "key d+ctrl; " + query + "definition.png",
        "key SPACE; sleep 0.3; " + build + "sleep 0.4; shot @dirty.png",
        # Cached lookups work without the compiler. A dirty draft must
        # fall back to tsgo, which now lives in that same SD image.
        r"serial mv /sd/off.bin /sd/oxide/probe-a.bin\n; sleep 0.4",
        "key h+ctrl; " + query + "fallback.png; key ESC; sleep 0.4",
        "key z+ctrl; sleep 0.4",
        r"serial mv /sd/oxide/probe-a.bin /sd/off.bin\n; sleep 0.4",
        r"serial mv /sd/kind.d.ts /sd/saved.d.ts\n; sleep 0.4; serial mv /sd/next.d.ts /sd/kind.d.ts\n; sleep 0.5",
        build + "waitnew VM exit; sleep 0.4; shot @decl-miss.png", back,
        r"serial mv /sd/kind.d.ts /sd/next.d.ts\n; sleep 0.4; serial mv /sd/saved.d.ts /sd/kind.d.ts\n; sleep 0.5",
        build + "waitnew VM exit; sleep 0.4; shot @decl-hit.png", back,
        r"serial mv /sd/seed.js /sd/old.js\n; sleep 0.4; serial mv /sd/new.js /sd/seed.js\n; sleep 0.5",
        build + "waitnew VM exit; sleep 0.4; shot @miss.png", back,
        r"serial mv /sd/off.bin /sd/oxide/probe-a.bin\n; sleep 0.4",
        build + "sleep 0.4; key ESC; sleep 1",
        build + "waitnew VM exit; sleep 0.4; shot @rebuilt.png", back,
        "key o+ctrl; sleep 0.4; key w; key ENTER; sleep 0.5",
        build + "waitnew VM exit; sleep 0.4; shot @error.png", back,
        "key o+ctrl; sleep 0.4; key c; key ENTER; sleep 0.5",
        build + "waitnew VM exit; sleep 0.4; shot @tsx.png", back,
        "key F5; waitnew UI mounted; sleep 0.4; shot @preview.png",
        r"key HOME; sleep 1; serial ps -p\n; sleep 0.4; serial cores\n; wait jobs running: 0; sleep 0.3",
    ]
    run = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img",
                          "--sd", card, "--timeout", "160", "--run",
                          "; ".join(steps).replace("@", str(shots)+"/")],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(run.stdout.decode(errors="replace"))
    run.check_returncode()
    assert run.stdout.count(b"CZC query hover") == 1
    assert run.stdout.count(b"CZC query definition") == 1
    assert run.stdout.count(b"CZC built") == 3 and run.stdout.count(b"CZC hit") == 2
    assert run.stdout.count(b"CZC failed") == 3
    assert b"VM exit 130" in run.stdout.split(b"CZC built")[1]
    assert b"jsapp" not in run.stdout.rsplit(b"PPID", 1)[-1]
    def read(name):
        return subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::"+name])
    assert read("Xcalc.ts") == entry.read_bytes()
    cache = read("Xcalc.ts.oxc")
    assert cache.startswith(b"CZC1") and hashlib.sha256(new.read_bytes()).digest() in cache
    assert hashlib.sha256(dep.read_bytes()).digest() not in cache
    assert b"graph-v4" in cache and hashlib.sha256(decl.read_bytes()).digest() in cache
    assert hashlib.sha256(changed.read_bytes()).digest() not in cache
    assert read("Counter.tsx.oxc").startswith(b"CZC1")
    assert b"Wrong.ts.oxc" not in subprocess.check_output(
        ["mdir", "-b", "-i", f"{card}@@1048576", "::/"])
