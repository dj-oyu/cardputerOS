"""QEMU: manual conflict resolution across worktrees and boots."""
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
    card = root / "resolve.img"
    fat = f"{card}@@1048576"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-firmware", "--no-music",
                    "-B", build, "-o", card,
                    "--extra", f"{build / 'apps' / 'czgit.app'}=apps/czgit.app"], check=True)
    def put(name, data):
        src = root / "input"
        src.write_bytes(data)
        checkout.put(fat, src, name + "/a")

    main, rx = "cd /sd/wt/stable", "cd /sd/wt/agent"
    base = b"int delay = 10;\r\nbase\r\nx\r\ny\r\nretry = 2;"
    ours = base.replace(b"10", b"20").replace(b"base", b"local").replace(b"2;", b"4;")
    theirs = base.replace(b"10", b"30").replace(b"y\r\n", b"radio\r\n").replace(b"2;", b"6;")
    boot("czgit init", "czgit checkout main stable")
    put("stable", base)
    boot(main, "czgit add a", "czgit commit -m base", "czgit branch rx main", "czgit worktree add agent rx")
    put("agent", theirs)
    put("stable", ours)
    menu = ["RIGHT", "DOWN", "RIGHT"]
    ui = ["RIGHT","RIGHT","DOWN","RIGHT"] + ["DOWN"]*5 + ["RIGHT", "sleep 0.4", "ENTER", "sleep 1",
        "conflict.png", "RIGHT", "choose.png", "RIGHT", "sleep 0.7", "second.png"]
    boot(rx, "czgit add a", "czgit commit -m radio", main, "czgit add a", "czgit commit -m local", ui=ui)
    assert read("wt/stable/a") == ours
    db = snapshot()
    assert db.execute("select count(*) from decisions").fetchone() == (1,)
    assert db.execute("select count(*) from revisions").fetchone() == (4,)
    db.close()
    log = boot(main, "czgit resolve", "czgit resolve undo", "czgit resolve ours", "czgit worktree remove stable", "czgit resolve --continue")
    assert "Finish or abort czgit resolve first" in log
    assert "retry = 6;" in log and "int delay = 20;" in log and "Conflict: a" in log
    assert read("wt/stable/a") == ours
    ui = menu + ["RIGHT", "sleep 0.5", "RIGHT", "DOWN", "RIGHT", "sleep 0.7",
        "resolved.png", "RIGHT", "RIGHT", "sleep 0.4", "ENTER", "sleep 1", "resolved-home.png"]
    boot(main, ui=ui)
    merged = b"int delay = 20;\r\nlocal\r\nx\r\nradio\r\nretry = 6;"
    assert read("wt/stable/a") == merged
    db = snapshot()
    assert db.execute("select * from merges").fetchall() == [(-4, -2)]
    assert not db.execute("select * from pending").fetchall()
    db.close()
    print("GUI: two hunks, undo, reboot, resume and two parents passed")
    log = boot(main, "czgit revert rx", "czgit resolve edit combined", "czgit resolve --abort", "czgit fsck")
    assert "Aborted" in log and "fsck: OK" in log and read("wt/stable/a") == merged
    log = boot(main, "czgit revert rx", "czgit resolve edit combined", "czgit resolve --continue")
    assert read("wt/stable/a") == b"combined\r\nlocal\r\nx\r\ny\r\nretry = 2;"
    log = boot(main, "czgit cherry-pick rx", "czgit resolve theirs", "czgit resolve --continue")
    picked = merged.replace(b"20", b"30")
    assert read("wt/stable/a") == picked
    print("revert, edit, abort, CRLF, cherry-pick passed")

    put("stable", picked.replace(b"30", b"40"))
    boot(main, "czgit add a")
    put("stable", picked.replace(b"30", b"50"))
    boot(main, "czgit stash")
    target = picked.replace(b"30", b"60")
    put("stable", target)
    log = boot(main, "czgit add a", "czgit commit -m target", "czgit stash pop", "czgit resolve",
               "czgit resolve theirs", "czgit resolve edit replacement", "czgit stash list")
    assert "index L1" in log and "work L1" in log and "stash@{0}" in log
    assert read("wt/stable/a") == target
    log = boot(main, "czgit resolve --continue", "czgit status", "czgit fsck")
    assert "MM a" in log and "fsck: OK" in log
    assert read("wt/stable/a") == target.replace(b"int delay = 60;", b"replacement")
    db = snapshot()
    assert db.execute("select data from staged join blobs using(hash)").fetchone() == (picked.replace(b"30", b"40"),)
    assert db.execute("select count(*) from shelves").fetchone() == (0,)
    db.close()
    print("stash pop index and work resolved separately, retained until continue")

    # Overlay conflicts use the local bytes only for the disk result.
    boot(main, "czgit stash push -m saved")
    put("stable", target.replace(b"60", b"70"))
    log = boot(main, "czgit stash apply", "czgit resolve", "czgit resolve ours",
               "czgit filter-repo --path a --invert-paths --force", rx, "czgit resolve")
    assert "unstaged L1" in log and "before filtering" in log and "No pending conflict" in log
    put("stable", target.replace(b"60", b"80"))
    log = boot(main, "czgit resolve --continue", "czgit resolve --abort", "czgit stash list")
    assert "Conflict changed" in log and "Aborted" in log and "saved" in log
    assert read("wt/stable/a") == target.replace(b"60", b"80")
    log = boot(main, "czgit stash apply", "czgit resolve ours", "czgit resolve --continue", "czgit stash list")
    assert "Applied stash" in log and "saved" in log
    assert read("wt/stable/a") == target.replace(b"60", b"80")
    print("worktree scope, stale local refusal, filter guard and stash apply passed")

    # Binary and deletion conflicts are whole-file choices.
    put("agent", b"sensor\0A")
    boot(rx, "czgit stash")
    put("agent", b"sensor\0B")
    log = boot(rx, "czgit add a", "czgit commit -m binary", "czgit stash pop", "czgit resolve",
               "czgit resolve theirs", "czgit resolve --continue")
    assert "[binary]" in log and read("wt/agent/a") == b"sensor\0A"
    log = boot(rx, "rm a", "czgit stash", "echo updated > a", "czgit add a", "czgit commit -m changed",
               "czgit stash pop", "czgit resolve", "czgit resolve theirs", "czgit resolve --continue",
               "czgit status", "czgit fsck")
    assert "[deleted]" in log and " D a" in log and "fsck: OK" in log
    db = snapshot()
    assert not db.execute("select * from pending").fetchall()
    assert not db.execute("select * from decisions").fetchall()
    db.close()
    print("binary and deletion choices passed")
