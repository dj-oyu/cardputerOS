"""Compare both font modes and boot again from the same disposable card."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile
from czlib import read_png

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
build = parser.parse_args().B
shots = build / "font-shots"
shots.mkdir(exist_ok=True)

with tempfile.TemporaryDirectory(dir=build) as tmp:
    card = Path(tmp) / "card.img"
    view = Path(tmp) / "App.tsx"
    view.write_bytes(('export default function App() {\n'
                      '  const count: number = 42;\n'
                      '  return <Column gap={4}>\n'
                      '    <Text>日本語 Hello! {count}</Text>\n'
                      '    <Button onPress={redraw}>Go</Button>\n'
                      '  </Column>;\n}\n'
                      '// iW 0O 1l _ | [] {} <> != +-* /').encode())
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                    "--no-firmware", "-B", build, "-o", card,
                    "--extra", f"{view}=App.tsx"], check=True)

    def boot(sequence):
        start = (r"wait boot complete; sleep 1; serial app zcode\n; sleep 0.8; "
                 "key o+ctrl; sleep 0.4; key a; key ENTER; sleep 0.5; key END; sleep 0.4; ")
        subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                        "--sd", card, "--timeout", "35", "--run",
                        (start + sequence).replace("@", str(shots) + "/")], check=True)

    settings = "key m+ctrl; sleep 0.3; key UP; key UP; sleep 0.3; shot @menu.png; key ENTER; sleep 0.4; "
    boot("shot @smooth.png; " + settings + "shot @choices.png; key DOWN; sleep 0.4; shot @choose-sharp.png; "
         "key ENTER; sleep 0.6; shot @sharp.png; sleep 2.5")
    boot("shot @restored.png; " + settings + "key UP; key ESC; key ESC; sleep 0.4; shot @cancel.png; "
         + settings + "key UP; key ENTER; sleep 0.6; shot @again.png; sleep 2.5")
    def body(name):
        w, h, rows = read_png(shots / (name + ".png"))
        return rows[13*h//170:157*h//170]
    smooth, sharp = body("smooth"), body("sharp")
    assert smooth == body("again") and sharp == body("restored") == body("cancel")
    def colors(rows):
        return {row[i:i+3] for row in rows for i in range(0, len(row), 3)}
    assert len(colors(smooth)) > 30 and len(colors(sharp)) <= 12, (len(colors(smooth)), len(colors(sharp)))
    def cursor(rows):
        # Longest white vertical run in the active line is the caret.
        return [x for x in range(0, len(rows[0]), 3)
                if all(r[x:x+3] == b"\xff\xff\xff" for r in rows[3:11])]
    scale = len(sharp[0]) // (320 * 3)
    columns = len(view.read_bytes().splitlines()[0])
    for rows, advance in [(smooth, 5), (sharp, 6)]:
        x = (27 + columns * advance) * scale
        assert cursor(rows) == [3 * i for i in range(x, x + scale)]
    # First 'e' in export, copied directly from the 6x8 bitmap.
    for y, bits in enumerate([0, 0, 0x30, 0x58, 0x60, 0x38, 0, 0]):
        row = sharp[(2 + y) * scale]
        for x in range(6):
            i = (27 + x) * scale * 3
            assert (row[i:i+3] != row[:3]) == bool(bits & (128 >> x))
    assert subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::App.tsx"]) == view.read_bytes()
    print("Verified AA on/off, caret alignment, reboot persistence and unchanged source")
