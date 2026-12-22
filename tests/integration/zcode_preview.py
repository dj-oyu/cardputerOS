"""Exercise a dirty TSX draft, modal input, cancellation, HOME and JS output."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

p = argparse.ArgumentParser()
p.add_argument("-B", type=Path, required=True)
p.add_argument("--esbuild", action="store_true")
p.add_argument("--gzip", action="store_true")
args = p.parse_args()
b = args.B
shots = b / "preview-shots"
shots.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=b) as tmp:
    card = Path(tmp) / "preview.img"
    tools = b / "tools/typescript"
    if args.gzip:
        tools = Path(tmp) / "typescript"
        subprocess.run([sys.executable, "lib/typescript/pack.py", b / "ts.tgz",
                        tools, "--node", "--gzip"], check=True)
    js = Path(tmp) / "demo.js"
    js.write_text('console.log("Hello from JS", 7 * 6)')
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", b, "-o", card, "--extra", f"{tools}=tools/typescript",
                    "--extra", "lib/node/sd=tools/node", "--extra", "examples/node/Counter.tsx=Counter.tsx",
                    "--extra", f"{js}=Demo.js",
                    *(["--extra", f"{b}/gen/lib_tamago/probe.bin=probe.bin"] if args.esbuild else [])], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial app zcode\n; sleep 0.8",
        "key o+ctrl; sleep 0.5; key d; key ENTER; sleep 0.6; key F5; waitnew VM exit 0; sleep 0.5; shot @js.png",
        r"key ESC; sleep 0.4; key o+ctrl; sleep 0.4; key c; key ENTER; sleep 0.6; type let count = 7\x3b //; sleep 0.5",
        "key ESC; sleep 0.3; key DOWN; key DOWN; key DOWN; key DOWN; key DOWN; sleep 0.2; shot @menu.png",
        "key ENTER; wait UI mounted; sleep 0.5; shot @draft.png; key ENTER; sleep 0.4; shot @clicked.png",
        "key ESC; sleep 0.6; shot @back.png; key F5; waitnew UI mounted; sleep 0.4; shot @same.png",
        "key ESC; sleep 0.4; key ENTER+ctrl; waitnew TypeScript check complete; sleep 0.4",
        r"key BACKSPACE; key BACKSPACE; key BACKSPACE; key BACKSPACE; key BACKSPACE; type 9\x3b //; sleep 0.3",
        "key F5; waitnew UI mounted; sleep 0.4; shot @edited.png; key HOME; sleep 1",
        r"serial app zcode\n; sleep 0.8; key F5; sleep 0.6; key HOME; sleep 1",
        r"serial app zcode\n; sleep 0.8; shot @resume.png; key F5; waitnew UI mounted; sleep 0.5; shot @again.png",
        r"key HOME; sleep 0.7; serial ps -p\n; sleep 0.6",
    ]
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img",
                             "--sd", card, "--timeout", "100" if args.esbuild else "50", "--run",
                             "; ".join(steps).replace("@", str(shots) + "/")], stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    print(result.stdout.decode(errors="replace"))
    result.check_returncode()
    if args.esbuild:
        assert b"VM exit 1\n" not in result.stdout.replace(b"\r", b"")
        assert result.stdout.count(b"VM exit 130") >= 5
    assert b"jsapp" not in result.stdout.rsplit(b"PPID",1)[-1]
    draft, clicked, again = [(shots / (name+".png")).read_bytes() for name in ("draft","clicked","again")]
    assert draft != clicked and draft != again
    assert (shots / "edited.png").read_bytes() == again
    assert draft == (shots / "same.png").read_bytes()
    for name, src in [("Counter.tsx",Path("examples/node/Counter.tsx")), ("Demo.js",js)]:
        assert subprocess.check_output(["mtype","-i",f"{card}@@1048576","::"+name]) == src.read_bytes()
