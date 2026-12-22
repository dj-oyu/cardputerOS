"""zcode and czgitfs on a private QEMU SD. Build with CZ_ZCODE, CZ_NODE and CZ_CZGITFS."""
import argparse
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from czgit_fixture import database

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
build = parser.parse_args().B
shots = build / "zgit-shots"
shots.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=build) as tmp:
    card = Path(tmp) / "zgit.img"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", build, "-o", card, "--extra", "lib/node/sd=tools/node",
                    "--extra", f"{build}/apps/czgit.app=apps/czgit.app"], check=True)
    steps = ["wait boot complete", "sleep 1"]
    for cmd in ["czgit init", "czgit checkout main radio", "cd /wt/radio",
                "echo console.log(42) > app.js", "czgit add app.js", "czgit commit -m base",
                "echo console.log(43) > other.js", "czgit add other.js", "app zcode"]:
        steps += [f"serial {cmd}\\n", "sleep 1"]
    steps += [
        "key o+ctrl; sleep 0.4; shot @open.png; key ENTER; sleep 0.4; shot @trees.png",
        "key DOWN; key ENTER; sleep 0.4; key a; key ENTER; sleep 0.4; shot @source.png",
        "key END; key LEFT; type +1; key k+ctrl; sleep 0.4; shot @guard.png; key s+ctrl; sleep 1; shot @save.png",
        "key k+ctrl; sleep 0.5; shot @menu.png; key ENTER; sleep 0.4; shot @diff.png",
        "key ESC; sleep 0.4; key DOWN; key ENTER; sleep 0.4; shot @added.png",
        "key k+ctrl; sleep 0.4; shot @index.png; key ENTER; sleep 0.4; shot @cached.png",
        "key ESC; sleep 0.4; key ESC; sleep 0.4; key F5; sleep 1.5; shot @run.png",
        "key ESC; sleep 0.5; key k+ctrl; sleep 0.4; key DOWN; key ENTER; sleep 0.4; shot @unstaged.png",
        r"serial czgit status --porcelain=v2\n; sleep 0.8",
        "key k+ctrl; sleep 0.3; key DOWN; key ENTER; sleep 0.5",
        # A second writer changes the file while the menu is open. Neither the
        # stale unstage nor a later save may replace its version.
        "key k+ctrl; sleep 0.4; key DOWN",
        r"serial echo console.log(99) > app.js\n; sleep 0.8; key ENTER; sleep 0.5; shot @raced.png",
        "key k+ctrl; sleep 0.5; shot @changed.png; key s+ctrl; sleep 0.7; shot @refused.png",
        "key s+ctrl+shift; sleep 0.4; type /wt/radio/copy.js; key ENTER; sleep 0.8; shot @copy.png",
        "key HOME; sleep 0.8",
        r"serial czgit status --porcelain=v2\n; sleep 1; serial czgit fsck\n; sleep 1",
    ]
    log = subprocess.check_output([sys.executable, "tools/emu/czrun.py", "-k", build/"kernel8.img",
                                   "--sd", card, "--timeout", "80", "--run",
                                   "; ".join(steps).replace("@", str(shots)+"/")],
                                  stderr=subprocess.STDOUT).decode(errors="replace").replace("\r", "")
    print(log[log.find("boot complete"):])
    db = sqlite3.connect(":memory:")
    db.deserialize(database(f"{card}@@1048576"))
    work = dict(db.execute("SELECT path,data FROM working JOIN blobs USING(hash) WHERE tree='radio'"))
    index = dict(db.execute("SELECT path,data FROM staged JOIN blobs USING(hash) WHERE branch='main'"))
    print(work, index)
    assert index == {"app.js": b"console.log(42+1)\n", "other.js": b"console.log(43)\n"}
    assert work == {"app.js": b"console.log(99)\n", "other.js": index["other.js"], "copy.js": index["app.js"]}
    assert "1 .M N..." in log and "1 MM N..." in log
    assert "VM exit 0" in log and "fsck: OK" in log
    assert db.execute("SELECT count(*) FROM revisions").fetchone() == (2,)
    print("zcode worktree edit, stage, preview, fsck passed")
