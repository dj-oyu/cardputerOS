"""QEMU: native replay and stashes across worktrees and boots."""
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
shots = build / "git-shots"
shots.mkdir(exist_ok=True)


def boot(*commands, ui=()):
    commands = checkout.commands(commands)
    steps = ["wait boot complete", "sleep 1"]
    for i, cmd in enumerate(commands):
        steps += [f"serial {cmd}\\n", "sleep 1.5" if i == 0 else "sleep 0.5"]
    if ui:
        steps += [r"serial app czgit\n", "sleep 1"]
        for key in ui:
            if key.endswith(".png"):
                steps += ["sleep 0.5", f"shot {shots}/{key}"]
            elif key.startswith("sleep "):
                steps.append(key)
            else:
                steps.append(f"key {key}")
        steps += ["key HOME", "sleep 0.5"]
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                             "--sd", card, "--timeout", "75", "--run", "; ".join(steps)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log = result.stdout.decode(errors="replace").replace("\r", "")
    print(log[log.find("boot complete"):])
    result.check_returncode()
    return log


def read(name):
    if checkout.virtual and name.startswith("wt/"):
        _, tree, path = name.split("/", 2)
        return checkout.files(snapshot, tree)[path]
    return subprocess.check_output(["mtype", "-i", fat, "::" + name])


def snapshot():
    path = root / "check.db"
    path.write_bytes(checkout.snapshot(fat))
    db = sqlite3.connect(path)
    assert db.execute("pragma integrity_check").fetchone() == ("ok",)
    return db


def stable():
    if checkout.virtual:
        return checkout.files(snapshot, "stable")
    paths = subprocess.check_output(["mdir", "-i", fat, "-b", "::wt/stable"]).decode().splitlines()
    return {Path(p).name: read(p[3:]) for p in paths}


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    card = root / "replay.img"
    fat = f"{card}@@1048576"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-firmware", "--no-music",
                    "-B", build, "-o", card,
                    "--extra", f"{build / 'apps' / 'czgit.app'}=apps/czgit.app"], check=True)
    log = boot("czgit init", "czgit checkout main stable", "cd wt/stable", "echo base > a",
               "echo old > b", "czgit add a b", "czgit commit -m base", "czgit branch rx main",
               "czgit worktree add agent rx", "cd /sd/wt/agent", "echo radio > a", "rm b",
               "echo new > c", "czgit add a b c", "czgit commit -m tune",
               "cd /sd/wt/stable", "echo keep > d", "czgit add d", "czgit commit -m unrelated",
               "czgit cherry-pick rx", "czgit log")
    assert "czgit:" not in log and "commit main" in log
    picked = {"a": b"radio\n", "c": b"new\n", "d": b"keep\n"}
    assert stable() == picked
    db = snapshot()
    assert db.execute("SELECT message,parent FROM revisions WHERE id=-4").fetchone() == ("tune", -3)
    db.close()
    log = boot("cd wt/stable", "czgit cherry-pick rx", "czgit revert HEAD", "czgit show main",
               "echo planned > a", "czgit add a", "echo later > a", "rm b", "echo draft > note",
               "czgit stash push -m first", "czgit stash list")
    assert "No changes to apply" in log and 'Revert "tune"' in log and "stash@{0} main  first" in log
    clean = {"a": b"base\n", "b": b"old\n", "d": b"keep\n"}
    assert stable() == {**clean, "note": b"draft\n"}
    log = boot("cd wt/stable", "czgit stash push -u -m extra", "czgit stash list", "czgit stash show 1",
               "czgit gc --prune=now", "czgit fsck", "czgit stash apply 1",
               "czgit status", "czgit diff --cached", "czgit stash pop")
    assert "stash@{1} main  first\nMM a\n D b" in log and "fsck: OK" in log
    assert "MM a" in log and " D b" in log and "+planned" in log and "staged changes first" in log
    assert stable() == {"a": b"later\n", "d": b"keep\n"}
    log = boot("cd wt/stable", "czgit stash", "czgit stash drop 2", "echo collision > note",
               "czgit stash pop 1", "czgit stash list", "rm note", "czgit stash pop 1",
               "echo override > a", "czgit cherry-pick rx", "czgit stash pop", "czgit stash list")
    assert "Local change:" in log and "Applied stash@{1}" in log and "stash@{0}" in log
    assert stable() == {**clean, "note": b"draft\n", "a": b"override\n"}
    log = boot("cd wt/stable", "czgit add a", "czgit commit -m different", "czgit cherry-pick rx",
               "czgit stash pop", "czgit stash list", "czgit filter-repo --path a --invert-paths",
               "czgit filter-repo --path a --invert-paths --force", "czgit fsck")
    assert log.count("Conflict: a") == 2 and "stash_paths=1" in log and "fsck: OK" in log
    assert stable() == {**clean, "note": b"draft\n", "a": b"override\n"}
    db = snapshot()
    assert db.execute("select path from saves").fetchall() == [("b",)]
    assert db.execute("select count(*) from revisions").fetchone() == (7,)
    db.close()
    print("czgit: replay, inverse, conflicts, staged/unstaged, -u, stash stack, GC and filtering passed")

    # Exercise the worktree menu. Main is now the newest tip.
    menu = ["RIGHT", "DOWN", "RIGHT"]
    confirm = ["RIGHT", "sleep 0.4", "ENTER", "sleep 0.9"]
    ui = menu + ["DOWN"] * 6 + ["replay-menu.png"] + confirm
    ui += menu + ["DOWN"] * 7 + ["RIGHT", "shelf.png", "RIGHT", "DOWN", "stash-pop.png"] + confirm
    ui += ["RIGHT","RIGHT","RIGHT"] + ["DOWN"]*3 + ["revert.png"] + confirm
    ui += ["RIGHT","RIGHT","DOWN","RIGHT"] + ["DOWN"]*4 + ["cherry.png"] + confirm
    boot("cd wt/stable", "echo new > e", "czgit add e", "czgit commit -m gui",
         "echo temp > d", ui=ui)
    assert read("wt/stable/d") == b"temp\n" and read("wt/stable/e") == b"new\n"
    db = snapshot()
    assert db.execute("SELECT title FROM revisions ORDER BY id LIMIT 3").fetchall() == [
        ("gui",), ('Revert "gui"',), ("gui",)]
    assert db.execute("SELECT count(*) FROM shelves").fetchone() == (1,)
    db.close()
    print("czgit: GUI push, list, pop, revert and cherry-pick passed")

    # A regular file blocks the parent of a stashed path. A failed pop
    # must retain the stash and undo any earlier publications.
    log = boot("cd wt/stable", "mkdir nested", "echo one > nested/file", "echo two > z",
               "czgit stash push -u -m blocked", "echo blocker > nested", "czgit stash pop",
               "czgit stash list", "czgit fsck")
    assert "stash@{0} main  blocked" in log and "fsck: OK" in log
    assert stable() == {"b": b"old\n", "d": b"keep\n", "e": b"new\n", "nested": b"blocker\n"}
    log = boot("cd wt/stable", "rm nested", "czgit stash pop", "czgit fsck")
    assert "Applied stash@{0}" in log and "fsck: OK" in log
    assert read("wt/stable/nested/file") == b"one\n" and read("wt/stable/z") == b"two\n"
    assert checkout.virtual or not any(p.endswith((b"/.prev/", b"/.next/")) for p in
                   subprocess.check_output(["mdir", "-i", fat, "-b", "::wt"]).splitlines())
    print("czgit: blocked restore retained stash and working files, retry passed")
