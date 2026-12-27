"""Exercise esbuild, QuickJS and ShapoGFX over the Cardputer USB console."""
import argparse
from pathlib import Path
import re
import sys
import time

sys.path.insert(0, str(Path("tools").resolve()))
import czterm

cli = argparse.ArgumentParser()
cli.add_argument("--device", action="store_true", required=True)
cli.add_argument("--jsx", action="store_true", help="also test the .jsx loader")
cli.add_argument("-B", type=Path, required=True)
args = cli.parse_args()
folder = args.B
folder.mkdir(parents=True, exist_ok=True)
counter = Path("examples/node/Counter.tsx").read_text(encoding="utf8")
sources = {
    "math.ts": """export type Pair = readonly [number, number];
export const sum = ([x,y]: Pair): number => x+y;
export const unused = "UNUSED_SENTINEL";
""",
    "cli.ts": """import {sum, type Pair} from "./math.ts";
const values: Pair = [19,23];
console.log("es-ts-ok", await Promise.resolve(sum(values)));
""",
    "counter.tsx": 'import {sum} from "./math.ts";\n' +
                   counter.replace("let count = 0;", "let count: number = sum([0,0]);"),
}
if args.jsx:
    sources["view.jsx"] = counter
root = "/sd/esui"
ports = list(czterm.ports())
if len(ports) != 1:
    raise RuntimeError("Connect exactly one Cardputer Zero")
p = czterm.Port(ports[0], 5)


def run(cmd):
    status, out = p.run(cmd)
    print(cmd, status, out, flush=True)
    if status:
        raise RuntimeError(cmd)
    return out


def shot(name):
    time.sleep(0.65)
    for attempt in range(3):
        try:
            w, h, pixels, _ = czterm.fetch_screenshot(p, 30)
            break
        except czterm.CzError as error:
            if "not a whole BMP" not in str(error) or attempt == 2:
                raise
            print("Retrying incomplete screenshot", name, flush=True)
            time.sleep(0.5)
    assert (w,h) == (320,170)
    czterm.write_png(str(folder / (name + ".png")), pixels,w,h,2)
    return pixels


def bundle(src, dest, count):
    target = root + "/" + dest
    if args.jsx:
        out = run(f"esbuild {root}/{src} {target}")
    else:
        out = run(f"goprobe bundle {root}/{src} {target}")
    assert f"esbuild modules {count} " in out
    assert re.search(r"esbuild core=[1-3] worker_us=\d+ exit=0", out)
    if hasattr(czterm, "fetch_file"):
        data = czterm.fetch_file(p, target, 30)
    else:
        data = run("cat " + target).encode()
    (folder / dest).write_bytes(data)
    assert b"UNUSED_SENTINEL" not in data and b"from " not in data
    return data


def ui(name):
    run("jsapp " + root + "/" + name + ".js")
    time.sleep(1)
    assert "* jsview" in run("app list")
    try:
        assert "jsapp" in run("ps -p")
        # A sleeping display consumes the first key. Q has no JS View binding.
        run("kbd matrix 1 0")
        zero = shot(name + "-zero")
        run("kbd matrix 2 9")
        one = shot(name + "-one")
        run("kbd matrix 4 9")
        focus = shot(name + "-focus")
        run("kbd matrix 2 9")
        reset = shot(name + "-reset")
        assert len({zero,one,focus}) == 3 and zero == reset
        return zero,one,focus
    finally:
        if "* jsview" in run("app list"):
            run("kbd matrix 4 0")
            time.sleep(0.6)
        assert "jsapp" not in run("ps -p")


try:
    run("update status")
    assert "* launcher" in run("app list")
    if p.run("ls " + root)[0] == 0:
        raise RuntimeError("Refusing to overwrite " + root)
    run("mkdir " + root)
    for name,text in sources.items():
        path = folder/name
        path.write_bytes(text.encode())
        p.put(path, root + "/" + name)
    code = bundle("cli.ts","calc.js",2)
    assert b": Pair" not in code and b"export type" not in code
    assert "es-ts-ok 42" in run(f"node {root}/calc.js")
    assert b"UI.createElement" in bundle("counter.tsx","tsx.js",2)
    frames = ui("tsx")
    outputs = ["calc.js","tsx.js"]
    if args.jsx:
        assert b"UI.createElement" in bundle("view.jsx","jsx.js",1)
        assert frames == ui("jsx")
        outputs.append("jsx.js")
    assert "limit 4 of 4 cores" in run("cores")
    for name in [*sources,*outputs]:
        run("rm " + root + "/" + name)
    run("rmdir " + root)
    print("esbuild UI passed")
finally:
    p.close()
