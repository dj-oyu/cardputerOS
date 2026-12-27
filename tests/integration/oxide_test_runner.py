"""Run with -B <Oxide + ZClaw build>. Use only a private emulated SD."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
build = parser.parse_args().B
with tempfile.TemporaryDirectory(dir=build) as temp:
    card = Path(temp) / "test.img"
    subprocess.run([sys.executable, "examples/zclaw/image.py", "-B", build, "--emu",
                    "--no-precompile", "--no-firmware", "--no-music", "--set", "power.sleep_s=0",
                    "--extra", "tests/integration/total.test.ts=total.test.ts", "-o", card], check=True)
    steps = [
        r"wait boot complete; sleep 1; serial czgit init\n; waitnew commit main",
        r"serial czgit checkout main lab\n; waitnew /wt/lab main",
        r"sleep 0.5; serial cd /wt/lab\n; sleep 0.5; serial node --test\n; waitnew tests 0 pass 0 fail 0",
        r"serial cp /sd/total.test.ts /wt/lab/total.test.ts\n; sleep 1",
        r"""serial echo 'export function total(a:number,b:number){return a*b}' > total.ts\n; sleep 1""",
        r"serial node --test\n; waitnew tests 2 pass 1 fail 1; sleep 0.5",
        r"""serial echo 'export function total(a:number,b:number){return Number.isInteger(b)?a*b:0}' > total.ts\n; sleep 1""",
        r"serial node --test /wt/lab\n; waitnew tests 2 pass 2 fail 0; sleep 0.5",
    ]
    log = build / "oxide-test-runner.log"
    with log.open("wb") as output:
        subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                        "--sd", card, "--timeout", "90", "--run", "; ".join(steps)],
                       stdout=output, stderr=subprocess.STDOUT, check=True)
    text = log.read_text(errors="replace")
    assert "FAIL price / fraction" in text and "PANIC" not in text
    print("PASS node --test: empty, red, green")
