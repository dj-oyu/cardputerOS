"""QEMU-only comparison. One fresh traced VM per implementation."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
build = parser.parse_args().B
with tempfile.TemporaryDirectory(dir=build) as tmp:
    root = Path(tmp)
    scripts = root / "scripts"
    scripts.mkdir()
    (scripts / "bench.js").write_text(r"""
const mode = process.argv[2];
function legacy(s) {
    s = s.split("=")[0].replace(/-/g,"+").replace(/_/g,"/").replace(/[^A-Za-z0-9+/]/g,"");
    const out = Uint8Array.fromBase64(s.length%4 === 1 ? s.slice(0,-1) : s);
    return Object.setPrototypeOf(out,Buffer.prototype);
}
function into(s) {
    const out = new Uint8Array(s.length*3/4);
    const {written} = out.setFromBase64(s);
    return out.subarray(0,written);
}
const decode = {legacy, builtin:s=>Uint8Array.fromBase64(s), into, direct:s=>Buffer.from(s,"base64")}[mode];
const input = "YWJj".repeat(16384);
const warm = decode(input);
if (warm.length !== 49152 || warm.toBase64() !== input) throw Error("roundtrip");
const times = [];
for (let i=0; i<5; i++) {
    const start = process.hrtime.bigint();
    for (let j=0; j<8; j++) {
        const b = decode(input);
        if (b[0] !== 97 || b[b.length-1] !== 99) throw Error("decode");
    }
    times.push(Number(process.hrtime.bigint()-start)/8000);
}
times.sort((a,b)=>a-b);
console.log("median-us",mode,times[2],times[0],times[4]);
""")
    card = root / "sd.img"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", build, "-o", card, "--extra", "lib/node/sd=tools/node",
                    "--extra", f"{scripts}=scripts"], check=True)
    steps = ["wait boot complete"]
    for mode in ("legacy", "builtin", "into", "direct"):
        steps.append(f"sleep 0.5; serial node /sd/scripts/bench.js {mode}\\n; wait median-us {mode}")
    steps.append("sleep 0.5")
    subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                    "--sd", card, "--timeout", "90", "--run", "; ".join(steps)], check=True)
