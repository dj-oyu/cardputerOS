"""QEMU shell workflow. Inspect the actual FAT data after each boot."""
import argparse
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from czgit_fixture import Checkout

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
checkout = Checkout(parser)
build = checkout.build
wt = "/wt/" if checkout.virtual else "/sd/wt/"


def boot(*commands, ui=False):
    commands = checkout.commands(commands)
    steps = ["wait boot complete", "sleep 1"]
    for i, command in enumerate(commands):
        steps.extend([f"serial {command}\\n", "sleep 1.5" if i == 0 else "sleep 0.45"])
    if ui:
        shots = build / "git-shots"
        shots.mkdir(exist_ok=True)
        steps.extend([r"serial app czgit\n", "sleep 1", "key DOWN", "key RIGHT", "key DOWN", "key RIGHT",
                      "sleep 0.4", f"shot {shots}/index.png", "key DOWN", "key DOWN", "key ENTER",
                      "sleep 0.4", f"shot {shots}/status.png", "key ENTER", "sleep 0.4",
                      "key DOWN", "key DOWN", "key RIGHT", "sleep 0.4", f"shot {shots}/pending.png", "key LEFT", "key DOWN", "key RIGHT",
                      "sleep 0.4", f"shot {shots}/staged.png", "key HOME", "sleep 0.4"])
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                             "--sd", card, "--timeout", "45", "--run", "; ".join(steps)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    output = result.stdout.decode(errors="replace").replace("\r", "")
    print(output[output.find("boot complete"):])
    result.check_returncode()
    return output


def read(path):
    if checkout.virtual and path.startswith("wt/"):
        _, tree, name = path.split("/", 2)
        db = sqlite3.connect(":memory:")
        db.deserialize(checkout.snapshot(f"{card}@@1048576"))
        return checkout.files(lambda: db, tree)[name]
    return subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::" + path])


with tempfile.TemporaryDirectory() as tmp:
    card = Path(tmp) / "index.img"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                    "--no-firmware", "-B", build, "-o", card,
                    "--extra", f"{build / 'apps' / 'czgit.app'}=apps/czgit.app"], check=True)
    log = boot("czgit init", "czgit checkout main stable", "czgit branch rx main",
               "czgit worktree add agent rx", "cd wt/agent", "echo first > a", "echo two > b",
               "czgit add a missing", "czgit status --short", "echo temp > c",
               "czgit add c", "czgit restore --staged c", "rm c", "czgit add a b", "echo later > a",
               "czgit status", "czgit diff", "czgit diff --cached", "czgit ls-files",
               "czgit worktree remove agent", ui=True)
    for expected in ["Unknown file", "?? a\n?? b", "AM a\nA  b", "-first\n+later",
                     "+first\n", "+two\n", "a\nb\n", "Staged changes"]:
        assert expected in log, expected
    log = boot("cd wt/agent", "czgit restore --staged b", "czgit status", "czgit add b",
               "czgit commit -m two files", "czgit status", "cd /sd/wt/stable",
               "czgit merge --ff-only rx", "czgit log")
    assert "?? b" in log and "commit rx" in log and " M a" in log
    assert read("wt/stable/a") == b"first\n" and read("wt/stable/b") == b"two\n"
    assert read("wt/agent/a") == b"later\n"
    log = boot("cd wt/agent", "czgit add a", "czgit commit -m agent",
               "cd /sd/wt/stable", "rm b", "czgit status", "czgit add b",
               "czgit commit -m stable", "czgit merge --ff-only rx",
               "czgit branch test main", "czgit switch test", "czgit worktree list")
    assert " D b" in log and "Not a fast-forward" in log and wt + "stable test" in log
    path = Path(tmp) / "check.db"
    path.write_bytes(checkout.snapshot(f"{card}@@1048576"))
    db = sqlite3.connect(path)
    assert db.execute("PRAGMA integrity_check").fetchone() == ("ok",)
    assert db.execute("SELECT count(*) FROM revisions").fetchone() == (4,)
    assert db.execute("SELECT count(*) FROM staged").fetchone() == (0,)
    assert dict(db.execute("SELECT name,rev FROM tips")) == {"main": -3, "rx": -2, "test": -3}
    assert db.execute("SELECT count(*) FROM blobs").fetchone() == (3,)
    db.close()
    log = boot("cd wt/agent", "czgit rev-parse --show-toplevel", "czgit rev-parse --abbrev-ref HEAD",
               "czgit rev-parse --verify HEAD", "czgit branch prior rx", "echo staged > a",
               "czgit add a", "echo pending > a", "echo unknown > u", "czgit status --porcelain=v2",
               "czgit diff --name-only", "czgit diff --stat --cached", "czgit commit --amend --no-edit",
               "czgit diff --stat prior HEAD", "czgit commit --amend -m amended",
               "czgit log --format=subject=%s --grep=amended -n 1", "czgit fsck")
    for expected in [wt+"agent\n", "\nrx\n", "1 MM N... 100644 100644 100644 ", "? u\n",
                     "1 file changed, 1 insertion(+), 1 deletion(-)", "subject=amended", "fsck: OK"]:
        assert expected in log, expected
    assert log.count("commit rx ") == 2 and log.count("1 file changed") == 2
    with sqlite3.connect(":memory:") as checked:
        checked.deserialize(checkout.snapshot(f"{card}@@1048576"))
        def tip(branch):
            return checked.execute("SELECT id,parent,title,oid FROM revisions JOIN tips ON rev=id WHERE name=?",
                                   (branch,)).fetchone()
        old, new = tip("prior"), tip("rx")
        assert old[3] in log and old[0] != new[0] and old[1] == new[1] and new[2] == "amended"
        assert checked.execute("SELECT data FROM files JOIN blobs USING(hash) WHERE rev=? AND path='a'",
                               (new[0],)).fetchone() == (b"staged\n",)
    assert read("wt/agent/a") == b"pending\n"
    log = boot("cd wt/agent", "echo old > multi", "echo unchanged >> multi", "echo end >> multi",
               "czgit add multi", "echo new > multi", "echo unchanged >> multi", "echo updated >> multi",
               "czgit diff --stat")
    assert "multi | 4 ++--" in log
    print("czgit: stage rollback, staged snapshot, status, diff, per-tree commits, FF and divergence passed")
