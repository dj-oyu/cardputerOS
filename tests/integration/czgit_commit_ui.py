"""Shared czgit and zcode commit dialog, with CZ_CZGITFS, CZ_ZCODE and CZ_IME_SKK."""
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
shots = build / "commit-shots"
shots.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory() as tmp:
    card = Path(tmp) / "shared.img"
    dictionary = Path(tmp) / "zcode.skk"
    dictionary.write_bytes("にほんご\t日本語\n".encode().ljust(4096, b"\0"))
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", build, "-o", card, "--extra", f"{dictionary}=zcode.skk",
                    "--extra", f"{build}/apps/czgit.app=apps/czgit.app"], check=True)
    steps = ["wait boot complete", "sleep 1"]

    def cmd(line):
        steps.extend([f"serial {line}\\n", "sleep 1"])

    def message(name):
        steps.extend([f"shot @{name}-input.png", "key SPACE+ctrl; type Nihongo; key SPACE; sleep 0.6",
                      f"shot @{name}-skk.png", "key ENTER; sleep 0.4; key ENTER; sleep 0.5",
                      f"shot @{name}-confirm.png", "key ENTER; sleep 1"])

    for line in ["czgit init", "czgit checkout main radio", "cd /wt/radio",
                 "echo one > a.md", "echo two > b.md", "czgit add a.md b.md", "app zcode"]:
        cmd(line)
    steps += ["key k+ctrl; sleep 0.5; key DOWN; key ENTER; sleep 0.4; key a; key ENTER; sleep 0.5"]
    commit = "key k+ctrl; sleep 0.5; key DOWN; key DOWN; key ENTER; sleep 0.5"
    steps += [commit, "type cancelled; key ESC; sleep 0.5", commit, "type stale"]
    # Same number of entries but different staged bytes while typing.
    cmd("echo updated > b.md")
    cmd("czgit add b.md")
    steps += ["key ENTER; sleep 0.5; key ENTER; sleep 0.7; shot @stale.png; sleep 2", commit]
    message("zcode")
    steps += ["shot @saved.png; key HOME; sleep 0.8"]
    cmd("echo next > a.md")
    cmd("czgit add a.md")
    cmd("app czgit")
    steps += ["key RIGHT; key DOWN; key RIGHT; sleep 0.6; key k+ctrl; sleep 0.6; shot @file.png",
              "key ESC; sleep 0.5; key DOWN; key ENTER; sleep 0.5"]
    message("czgit")
    steps += ["key HOME; sleep 0.8"]
    cmd("czgit fsck")
    log = subprocess.check_output([sys.executable, "tools/emu/czrun.py", "-k", build/"kernel8.img",
                                   "--sd", card, "--timeout", "90", "--run",
                                   "; ".join(steps).replace("@", str(shots)+"/")],
                                  stderr=subprocess.STDOUT).decode(errors="replace").replace("\r", "")
    print(log[log.find("boot complete"):])
    db = sqlite3.connect(":memory:")
    db.deserialize(database(f"{card}@@1048576"))
    messages = db.execute("SELECT id,parent,message FROM revisions ORDER BY id DESC").fetchall()
    print(messages)
    assert messages == [(0, None, "Initial empty tree"), (-1, 0, "日本語"), (-2, -1, "日本語")]
    assert not db.execute("SELECT 1 FROM staged").fetchone()
    for rev, data in [(-1, b"one\n"), (-2, b"next\n")]:
        assert dict(db.execute("SELECT path,data FROM files JOIN blobs USING(hash) WHERE rev=?",
                               (rev,))) == {"a.md": data, "b.md": b"updated\n"}
    assert "fsck: OK" in log
    print("shared SKK commits, cancellation and stale index protection passed")
