"""Bundle Hono in a TamaGo worker and serve a loopback request with QuickJS."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path("tools").resolve()))
from mkimage import sd_read

cli = argparse.ArgumentParser()
cli.add_argument("-B", type=Path, required=True)
cli.add_argument("--hono", type=Path, required=True, help="output directory of hono_stage.py")
args = cli.parse_args()
b = args.B
probe = b / "gen/lib_tamago"
with tempfile.TemporaryDirectory(dir=b) as tmp:
    card = Path(tmp) / "es.img"
    entry = Path(tmp) / "entry.ts"
    entry.write_text('import "./h/main.js";\nconst ok: number = 42;\nconsole.log("ts-ok", ok);\n')
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", b, "-o", card, "--extra", "lib/node/sd=tools/node",
                    "--extra", f"{probe}/probe.bin=probe.bin",
                    "--extra", f"{probe}/esbuild.LICENSE.md=esbuild.LICENSE.md",
                    "--extra", f"{args.hono}=h", "--extra", f"{entry}=entry.ts"], check=True)
    js = r"serial goprobe bundle /sd/h/main.js /sd/out.js\n"
    ts = r"serial goprobe bundle /sd/entry.ts /sd/out.js\n"
    done = "waitnew esbuild total_us=; sleep 0.4"
    serve = r"serial node /sd/out.js\n; waitnew hono-ok; sleep 0.4"
    steps = [
        "wait boot complete; sleep 1",
        js, done, serve,
        ts, "waitnew esbuild module checkpoint", "serialhex 03", done, serve,
        ts, done, serve,
        r"serial mv /sd/h/dist/index.js /sd/missing.js\n; sleep 0.4",
        js, done, serve,
        r"serial cores\n; waitnew limit 4 of 4 cores; sleep 0.3",
    ]
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", b / "kernel8.img",
                             "--sd", card, "--timeout", "30", "--run", "; ".join(steps)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=180)
    log = result.stdout.decode(errors="replace")
    print(log)
    result.check_returncode()
    output = sd_read(card, "/out.js")
    assert b"ts-ok" in output and b"node:http" in output and b": number" not in output
    assert b"./dist/index.js" not in output
assert re.findall(r"esbuild total_us=\d+ status=(\d+)", log) == ["0", "130", "0", "1"]
assert re.findall(r"esbuild modules (\d+)", log) == ["25", "26"]
assert len(re.findall(r"esbuild core=[1-3] worker_us=\d+ exit=0", log)) == 2
assert log.count("hono-ok") == 4 and log.count("ts-ok 42") == 2
assert "cannot read /sd/h/dist/index.js" in log and "heap check failed" not in log
assert log.count("esbuild save_us") == 2
print("esbuild Hono JS/TS, cancellation and missing import passed")
