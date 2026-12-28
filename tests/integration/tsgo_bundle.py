"""Compare G7 ESM and a guest-built Rollup bundle in the same QEMU boot."""
import argparse
from pathlib import Path
import re
from statistics import median
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path("tools").resolve()))
from mkimage import sd_read
from rollup import prepare

cli = argparse.ArgumentParser()
cli.add_argument("-B", type=Path, required=True)
b = cli.parse_args().B
folder = prepare(b)
fixtures = {
    "Lib": """export interface Box<T> { value: T }
export function read<T>(box: Box<T>): T { return box.value; }
export function unused() { return "UNUSED_SENTINEL"; }
""",
    "Main": """import { read, type Box } from "./Lib.js";
const box: Box<number> = { value: 42 };
console.log("pipe-result", read(box), "日本語", Math.round(process.uptime()*1e6), process.memoryUsage().peakRss);
""",
}
runs = 4
with tempfile.TemporaryDirectory(dir=b) as tmp:
    card = Path(tmp) / "bundle.img"
    cmd = [sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
           "-B", b, "-o", card, "--extra", "lib/node/sd=tools/node",
           "--extra", f"{b}/gen/lib_tamago/probe.bin=probe.bin", "--extra", f"{folder}=tools/bundle"]
    steps = ["wait boot complete; sleep 1"]
    for name, source in fixtures.items():
        path = Path(tmp) / (name + ".ts")
        path.write_bytes(source.encode())
        cmd.extend(["--extra", f"{path}={path.name}"])
        steps.append(rf"serial goprobe emit /sd/{name}.ts /sd/{name}.js\n; waitnew G7 total_us=; sleep 0.4")
    subprocess.run(cmd, check=True)
    bundle = r"serial node /sd/tools/bundle/bundle.mjs /sd/Main.js /sd/Bundle.js\n"
    steps.append(bundle + "; waitnew bundle-ok; sleep 0.5")

    def run(name):
        steps.append(rf"serial node /sd/{name}.js\n; waitnew pipe-result 42; sleep 0.4")

    for i in range(runs):
        for module in (("Main", "Bundle") if i % 2 == 0 else ("Bundle", "Main")):
            run(module)
    steps.append(r"serial mv /sd/Lib.js /sd/Gone.js\n; sleep 0.5")
    steps.append(bundle + "; waitnew Error; sleep 0.5")
    run("Bundle")
    steps.append(r"serial cores\n; waitnew jobs running: 0; sleep 0.3")
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img",
                             "--sd", card, "--timeout", "30", "--run", "; ".join(steps)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=180)
    log = result.stdout.decode(errors="replace")
    print(log)
    result.check_returncode()
    output = sd_read(card, "/Bundle.js")
    lib = sd_read(card, "/Gone.js")
    main = sd_read(card, "/Main.js")
    assert b"UNUSED_SENTINEL" in lib and b"UNUSED_SENTINEL" not in output
    assert b"./Lib.js" in main and b"./Lib.js" not in output
    assert b"interface" not in lib and b"Box" not in main

assert "heap check failed" not in log
assert re.findall(r"G7 total_us=\d+ status=(\d+)", log) == ["0", "0"]
assert log.count("bundle-ok") == 1
assert f"bundle-ok 2 {len(lib)+len(main)} {len(output)} " in log
samples = re.findall(r"pipe-result 42 日本語 (\d+) (\d+)", log)
assert len(samples) == 2*runs + 1
for offset, label in enumerate(["ESM", "bundle"]):
    pairs = [samples[2*i + (offset ^ (i % 2))] for i in range(runs)]
    print(label, "median uptime_us / VM peak bytes", *(median(map(int, col)) for col in zip(*pairs)))
print("G7 bundle and QuickJS execution passed")
