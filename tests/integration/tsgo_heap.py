"""Prepare a large TypeScript file in the fixed Go arena, on QEMU only.

A concurrent mark phase that never ends used to fill the arena here
(lib/tamago/README.md, "Garbage collection").
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
parser.add_argument("--runs", type=int, default=3)
args = parser.parse_args()
b = args.B

# About 110 KB of generic classes, unions and destructuring, all type checked.
count = 125
parts = ["type Json = null|boolean|number|string|Json[]|{[k:string]:Json};",
         "interface Shape {kind:string; area():number}"]
for i in range(count):
    parts.append(f"""export interface Item{i}<T extends Json> {{ id: number; value: T; next?: Item{i}<T>; tags: readonly string[] }}
export class Box{i}<T extends Json> implements Shape {{
  readonly kind = "box{i}" as const; #n = {i}; static made = 0;
  constructor(private items: Item{i}<T>[], public w: number = {i}) {{ Box{i}.made++; }}
  area(): number {{ return this.w * this.#n; }}
  get first(): T | undefined {{ return this.items[0]?.value; }}
  async pick<K extends keyof Item{i}<T>>(k: K): Promise<Item{i}<T>[K][]> {{ return this.items.map(x => x[k]); }}
  walk(): number[] {{ return this.items.map(({{id, tags: [a = "-", ...rest]}}) => id + a.length + rest.length); }}
}}
export function f{i}(s: Box{i}<number> | string | {{kind: "n"; n: number}}): number {{
  if (typeof s === "string") return s.replace(/[a-z]+/gi, m => `${{m}}{i}`).length;
  switch (s.kind) {{ case "n": return s.n ** 2; default: return s.area(); }}
}}""")
parts.append("console.log(" + "+".join(f'f{i}("x")' for i in range(count)) + ");")

with tempfile.TemporaryDirectory(dir=b) as tmp:
    card = Path(tmp) / "heap.img"
    source = Path(tmp) / "big.ts"
    source.write_text("\n".join(parts))
    cmd = [sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware", "-B", b, "-o", card]
    steps = ["wait boot complete; sleep 1"]
    # One name per run, so that each of them compiles instead of reading the cache.
    for i in range(args.runs):
        cmd += ["--extra", f"{source}=big{i}.ts"]
        steps.append(rf"serial node --prepare /sd/big{i}.ts\n; waitnew prepared|cannot|Check SD; sleep 0.5")
    subprocess.run(cmd, check=True)
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img", "--sd", card,
                             "--timeout", "60", "--run", "; ".join(steps)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=240)
log = result.stdout.decode(errors="replace")
print(log)
result.check_returncode()
done = len(re.findall(r"prepared", log))
if "cannot allocate" in log or done != args.runs:
    sys.exit(f"FAIL: {done} of {args.runs} compiles finished")
print(f"Verified {args.runs} compiles of a {source.name} of {len(chr(10).join(parts))} bytes")
