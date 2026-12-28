"""Machine code of TinyGL sketches (lib/tgl/jit.c) against the register VM, in QEMU.

Needs a kernel of its own:
  python3 tools/build.py -B build/tgljit -j8 --strict -D CZ_SELFTEST_TGL
  python3 tools/mkimage.py --emu -B build/tgljit
  python3 tests/integration/tgl_jit.py -B build/tgljit

The programs run in several QEMUs at once.  The last part prints the CPU work
of the V3D benchmark's scenes: QEMU counts instructions (1 ns each), so these
are not times of the device.  Scenes 5 and 6 need the V3D: their native
version stops at once."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
build = parser.parse_args().B
JOBS = ["language", "parts", "scenes 0 0 /sd/gl/v3dbench.c"]
JOBS += [f"random 1500 {seed}" for seed in (1, 77, 4242, 99, 123456, 31337)]
JOBS += ["fuzz 1000 5 /sd/gl/cube.c", "fuzz 1000 6 /sd/gl/torus.c", "fuzz 1000 7 /sd/gl/waves.c", "fuzz 600 8 /sd/gl/v3dbench.c"]
PROGRAMS = sorted(Path("tests/host/tgl/gl").glob("*.c"))      # OpenGL 1.x with GLUT, lists, textures ...
JOBS += [f"fuzz 60 {n} /sd/gl1/{p.name}" for n, p in enumerate(PROGRAMS, 1)]

with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    card = tmp / "card.img"
    shutil.copy(build / "sd.img", card)
    env = dict(os.environ, MTOOLS_SKIP_CHECK="1")
    for folder, files in (("gl", Path("examples/tinygl").glob("*.c")), ("gl1", PROGRAMS)):
        subprocess.run(["mmd", "-i", f"{card}@@1048576", f"::{folder}"], check=True, env=env, stdin=subprocess.DEVNULL)
        subprocess.run(["mcopy", "-i", f"{card}@@1048576", *files, f"::{folder}/"], check=True, env=env, stdin=subprocess.DEVNULL)

    def run(job):
        own = tmp / (re.sub(r"\W+", "_", job) + ".img")
        shutil.copy(card, own)
        count = ["--qemu-arg=-icount", "--qemu-arg=shift=0"] if job.startswith(("scenes", "parts")) else []
        r = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img", "--sd", own, "--timeout", "120", *count,
                            "--run", f"wait boot complete; sleep 1; serial tgltest {job}\\n; wait tgltest .*: .* checks"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        own.unlink()
        done = re.search(r"tgltest \w+: (\d+) checks, (\d+) failures, (\d+) compared, (\d+) undefined", r.stdout)
        good = r.returncode == 0 and done and "PANIC" not in r.stdout and done[2] == done[4] == "0"
        return job, good, done[0] if done else "no result", r.stdout

    failed = 0
    with ThreadPoolExecutor(min(len(JOBS), max(1, (os.cpu_count() or 2) // 2))) as pool:
        for job, good, line, log in pool.map(run, JOBS):
            print("PASS" if good else "FAIL", job, "-", line)
            for text in re.findall(r"^(?:scene|open|FAIL|.*\|).*", log, re.M) if job.startswith(("scenes", "parts")) else []:
                print("    " + text.strip())
            if not good:
                failed += 1
                print(log[-3000:])
sys.exit(failed != 0)
