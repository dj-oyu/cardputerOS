"""Run JS in the guest only, from a disposable FAT card."""
import argparse
import re
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
parser.add_argument("--typescript", action="store_true")
parser.add_argument("--trace", action="store_true")
args = parser.parse_args()
build = args.B
with tempfile.TemporaryDirectory(dir=build) as tmp:
    card = Path(tmp) / "node.img"
    files = Path(tmp) / "scripts"
    files.mkdir()
    (files / "value.js").write_text("export const value = 42;")
    (files / "demo.js").write_text("""
import process, {argv} from 'node:process';
import {setTimeout as sleep} from 'node:timers/promises';
import {setInterval, clearInterval} from 'node:timers';
import {value} from './value.js';
const events = [];
clearTimeout(setTimeout(() => events.push("bad"), 1));
Promise.reject("handled").catch(() => {});
queueMicrotask(() => events.push("micro"));
setTimeout(arg => {
    events.push(arg);
    Promise.resolve().then(() => events.push("job"));
}, 1, "first");
setTimeout(() => events.push("second"), 1);
let count = 0;
await new Promise(resolve => {
    const timer = setInterval(() => {
        if (++count === 2) { clearInterval(timer); resolve(); }
    }, 4);
});
console.log('order', events.join(','), count, await sleep(1, value), process.arch, argv[2]);
""")
    (files / "error.js").write_text("Promise.reject(new Error('unhandled-demo'));")
    (files / "pending.js").write_text("await new Promise(() => {});")
    (files / "wait.js").write_text("console.log('timer-ready'); setTimeout(() => {}, 60000);")
    (files / "cancel.js").write_text("""
import {writeFile} from 'node:fs/promises';
await writeFile('/sd/snapshot', 'old');
const data = new Uint8Array(1024 * 1024).fill(77);
for (let i = 0; i < 8; ++i) writeFile('/sd/snapshot', data);
setTimeout(() => console.log('write-ready'), 1);
""")
    (files / "halt.js").write_text("""
import {writeFile} from 'node:fs/promises';
import http from 'node:http';
const server = http.createServer((req, res) => res.write(new Uint8Array(32768)));
await new Promise(ok => server.listen(0, ok));
const response = await fetch('http://localhost:' + server.address().port);
setTimeout(() => console.log('download-ready'), 150);
await writeFile('/sd/snapshot', response.body);
""")
    (files / "check.js").write_text(r"""
import {readFile, readdir} from 'node:fs/promises';
const data = await readFile('/sd/snapshot');
if (data.length === 3 ? await readFile('/sd/snapshot','utf8') !== 'old' :
    data.length !== 1024 * 1024 || data.some(x => x !== 77)) throw Error('torn write');
if ((await readdir('/sd')).some(n => /^CZS?\d+\.(TMP|BAK)$/i.test(n))) throw Error('leftover');
console.log('snapshot-ok');
""")
    (files / "loop.js").write_text("console.log('loop-ready'); while (true) {}")
    (files / "memory.js").write_text("""
const refs = [];
for (let i = 0; i < 128; i++) refs.push(new ArrayBuffer(65536));
console.log("buffers", refs.length);
""")
    (files / "oom.js").write_text("""
const refs = [];
for (let i = 0; i < 48; i++) refs.push(new ArrayBuffer(1024 * 1024));
console.log("large-ok", refs.length);
""")
    (files / "demo.ts").write_text("const n: number = 42; console.log('emitted', n);")
    extra = []
    if args.typescript:
        extra = ["--extra", f"{build / 'tools/typescript'}=tools/typescript"]
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", build, "-o", card, "--extra", "lib/node/sd=tools/node",
                    "--extra", f"{files}=scripts", *extra], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial node /sd/scripts/demo.js test\n",
        "wait order micro,first,job,second 2 42 arm64 test",
        r"sleep 0.2; serial node /sd/scripts/error.js\n; wait unhandled-demo",
        r"sleep 0.2; serial node /sd/scripts/pending.js\n; wait unsettled top-level await",
        r"sleep 0.2; serial node /sd/scripts/wait.js\n; wait timer-ready; sleep 0.2; serialhex 03",
        r"sleep 0.3; serial node /sd/scripts/cancel.js\n; wait write-ready; serialhex 03",
        r"sleep 0.5; serial node /sd/scripts/halt.js\n; wait download-ready; serialhex 03",
        r"sleep 0.5; serial node /sd/scripts/check.js\n; wait snapshot-ok",
        r"sleep 0.3; serial node /sd/scripts/loop.js\n; wait loop-ready; sleep 0.2; serialhex 03",
        r"sleep 0.3; serial node /sd/scripts/memory.js\n; wait buffers 128",
        r"sleep 0.2; serial node --memory-limit-mib=32 /sd/scripts/oom.js\n; wait out of memory",
        r"sleep 0.2; serial node /sd/scripts/oom.js\n; wait large-ok 48",
        r"""sleep 0.3; serial node -e 'console.log(7*13,process.arch)'\n; wait 91 arm64""",
    ]
    if args.typescript:
        steps += [r"sleep 0.2; serial tsc /sd/scripts/demo.ts /sd/out.js\n; wait JavaScript saved",
                  r"sleep 0.2; serial node /sd/out.js\n; wait emitted 42"]
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                             "--sd", card, "--timeout", "55", "--run", "; ".join(steps + ["sleep 0.4"])],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(result.stdout.decode(errors="replace"))
    result.check_returncode()
    if args.trace:
        remaining = re.findall(rb"released_remaining=(\d+)", result.stdout)
        assert remaining == [b"0"] * (12 + args.typescript), remaining
    print("Verified ESM, timer order, cancellation, rejection handling and VM restart")
