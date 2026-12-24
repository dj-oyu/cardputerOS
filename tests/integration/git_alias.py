"""Check both command names on a private SD, including failures before init."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

from czgit_fixture import Checkout

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
checkout = Checkout(parser)
build = checkout.build
cases = [
    ("git push origin main", 1, "No remotes"),
    ("czgit clone URL", 1, "No remotes"),
    ("git nonsense", 1, "git help"),
    ("git help status", 0, "git status [--short"),
    ("git init", 0, "commit main"),
    ("czgit checkout main radio", 0, "radio main"),
    ("cd /sd/wt/radio", 0, ""),
    ("echo sample > a.js", 0, ""),
    ("git branch --show-current", 1, "git rev-parse --abbrev-ref HEAD"),
    ("git rev-parse --abbrev-ref HEAD", 0, "main"),
    ("git status -sb", 1, "git status [--short"),
    ("git add -A", 1, "git add FILE"),
    ("git stage a.js", 1, "git add FILE"),
    ("czgit status --short", 0, "?? a.js"),
    ("git add a.js", 0, ""),
    ("czgit status --short", 0, "A  a.js"),
    ("git status --short", 0, "A  a.js"),
    ("git diff --cached --name-only", 0, "a.js"),
    ("czgit restore --staged a.js", 0, ""),
    ("git status --short", 0, "?? a.js"),
    ("git log --oneline -n 1", 0, ""),
    ("git fsck", 0, "fsck: OK"),
]

with tempfile.TemporaryDirectory() as tmp:
    card = Path(tmp)/"alias.img"
    subprocess.run([sys.executable,"tools/mkimage.py","-B",build,"--emu","--no-music",
                    "--no-firmware","-o",card,"--extra",f"{build}/apps/czgit.app=apps/czgit.app"],check=True)
    steps = ["wait boot complete", "sleep 1"]
    for i, command in enumerate(checkout.commands([c[0] for c in cases])):
        steps += [f"serial {command}\\n","sleep 0.75",r"serial echo RC$?\n","sleep 0.3"]
    result = subprocess.run([sys.executable,"tools/emu/czrun.py","-k",build/"kernel8.img",
                             "--sd",card,"--timeout","42","--run","; ".join(steps)],
                            stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
    log = result.stdout.decode(errors="replace").replace("\r","")
    print(log[log.find("boot complete"):])
    result.check_returncode()
    chunks=log.split("echo RC$?\n")
    assert len(chunks)==len(cases)+1
    for i,(command,rc,expected) in enumerate(cases):
        assert chunks[i+1].startswith(f"RC{rc}\n"), (command,chunks[i+1])
        assert expected in chunks[i], (command,chunks[i])
    print("git and czgit share history, index, exit status and recovery hints")
