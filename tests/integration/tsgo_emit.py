"""Run trusted G7 fixtures in QEMU and execute emitted JS explicitly in QuickJS."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

cli = argparse.ArgumentParser()
cli.add_argument("-B", type=Path, required=True)
b = cli.parse_args().B
fixtures = {
    "Module.ts": """export interface Box<T> { value: T }
export enum Color { Red = 41, Blue }
export function read<T>(b: Box<T>): T { return b.value; }
""",
    "Main.ts": """import { read, Color, type Box } from "./Module.js";
const box: Box<number> = {value: Color.Blue};
const s: string = "日本語";
console.log("g7-module", read(box), s);
""",
    "View.tsx": """const UI = {
    Fragment: "F",
    createElement(t: string, props: unknown, ...children: string[]) {
        return t + "(" + children.join(",") + ")";
    }
};
const Text = "T";
const n: number = 42;
console.log("g7-tsx", <><Text>{n}</Text></>);
""",
    "Bad.ts": "const n: number = ;\n",
    "Large.ts": "let sum: number = 0;\n" + "sum += 1;\n" * 4000 + 'console.log("g7-large", sum);\n',
    "Types.ts": "interface Only { id: number }\n",
    "Keep.js": 'console.log("g7-original");\n',
}
with tempfile.TemporaryDirectory(dir=b) as tmp:
    card = Path(tmp) / "emit.img"
    cmd = [sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
           "-B", b, "-o", card, "--extra", "lib/node/sd=tools/node", "--extra", f"{b}/gen/lib_tamago/probe.bin=probe.bin"]
    for name, text in fixtures.items():
        path = Path(tmp) / name
        path.write_bytes(text.encode())
        cmd.extend(["--extra", f"{path}={name}"])
    subprocess.run(cmd, check=True)
    steps = ["wait boot complete; sleep 1"]

    def emit(src, dest):
        steps.append(rf"serial goprobe emit /sd/{src} /sd/{dest}\n; waitnew G7 total_us=; sleep 0.4")

    def run(dest, marker):
        steps.append(rf"serial node /sd/{dest}\n; waitnew {marker}; sleep 0.4")

    emit("Module.ts", "Module.js")
    emit("Main.ts", "Main.js")
    run("Main.js", "g7-module 42")
    emit("View.tsx", "View.js")
    run("View.js", "g7-tsx F")
    emit("Bad.ts", "Keep.js")
    run("Keep.js", "g7-original")
    steps.append(r"serial goprobe emit /sd/Large.ts /sd/Keep.js\n; waitnew G4 parser checkpoint; serialhex 03; waitnew status=130; sleep 0.4")
    run("Keep.js", "g7-original")
    emit("Large.ts", "Keep.js")
    run("Keep.js", "g7-large 4000")
    emit("Types.ts", "Keep.js")
    steps.append(r"serial cores\n; waitnew jobs running: 0; sleep 0.3")
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img",
                             "--sd", card, "--timeout", "30", "--run", "; ".join(steps)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=240)
    log = result.stdout.decode(errors="replace")
    print(log)
    result.check_returncode()
    sys.path.insert(0, str(Path("tools").resolve()))
    from mkimage import sd_read
    types = sd_read(card, "/Keep.js")
    assert types is not None and b"Only" not in types and b"g7-large" not in types, types
    assert b"interface" not in sd_read(card, "/Module.js")
    assert b"UI.createElement" in sd_read(card, "/View.js")

assert "heap check failed" not in log
assert re.findall(r"G7 total_us=\d+ status=(\d+)", log) == ["0", "0", "0", "1", "130", "0", "0"]
assert "TS1109 1:19" in log
assert log.count("g7-original") == 2
assert log.count("g7-module 42 日本語") == 1
assert log.count("g7-tsx F(T(42))") == 1
sizes = re.findall(r"G7 emit_us \d+ elapsed_us \d+ bytes (\d+)", log)
assert len(sizes) == 5 and int(sizes[-2]) > 32768 and int(sizes[-1]) == len(types)
assert log.count("G7 save_us") == 5
print("G7 emit and QuickJS execution passed")
