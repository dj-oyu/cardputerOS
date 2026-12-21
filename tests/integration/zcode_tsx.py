"""Verify JSX lowering and TSX checks in the guest without executing the app."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
build = parser.parse_args().B
shots = build / "tsx-shots"
shots.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=build) as tmp:
    card = Path(tmp) / "card.img"
    app = Path(tmp) / "App.tsx"
    app.write_text('export default function App() {\n'
                   '  return <Column gap={4}>\n'
                   '    <Text>Hello!</Text>\n'
                   '    <Button onPress={redraw}>Go</Button>\n'
                   '  </Column>;\n}\n', encoding="utf-8")
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                    "--no-firmware", "-B", build, "-o", card,
                    "--extra", f"{build / 'tools/typescript'}=tools/typescript",
                    "--extra", f"{app}=App.tsx"], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial tsc /sd/App.tsx /sd/App.js\n; wait JavaScript saved",
        # The picker also lists the emitted App.js, just before App.tsx.
        r"serial app zcode\n; sleep 0.8; key o+ctrl; sleep 0.4; key a; key DOWN; key ENTER; sleep 0.5",
        "shot @source.png; key ENTER+ctrl; wait TypeScript check complete; sleep 0.5; shot @checked.png",
        "key f+ctrl; sleep 0.4; type redraw; key ENTER; sleep 0.4; type 42; key ENTER+ctrl; sleep 2",
        "shot @error.png; key e+ctrl; sleep 0.3; type X; key s+ctrl; sleep 1; key HOME; sleep 1",
    ]
    subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                    "--sd", card, "--timeout", "110", "--run",
                    "; ".join(steps).replace("@", str(shots) + "/")], check=True)
    def read(name):
        return subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::" + name])
    output = read("App.js")
    for tag in (b"Column", b"Text", b"Button"):
        assert b"UI.createElement(" + tag in output, output
    assert b"React" not in output and b"jsx-runtime" not in output
    assert read("App.tsx") == app.read_bytes().replace(b"onPress={redraw}", b"XonPress={42}"), read("App.tsx")
    print("Verified TSX emission, unsaved prop diagnostic, jump and save")
