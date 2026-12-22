"""QEMU: rebase and conflict resolution across worktrees and boots."""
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
    card = root / "rebase.img"
    fat = f"{card}@@1048576"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-firmware", "--no-music",
                    "-B", build, "-o", card,
                    "--extra", f"{build / 'apps' / 'czgit.app'}=apps/czgit.app"], check=True)
    main, rx = "cd /sd/wt/stable", "cd /sd/wt/agent"
    def state():
        db = snapshot()
        tips = dict(db.execute("SELECT name,rev FROM tips"))
        rows = db.execute("SELECT id,parent,title FROM revisions ORDER BY id").fetchall()
        assert not db.execute("SELECT * FROM staged").fetchall()
        db.close()
        return tips, rows

    boot("czgit init", "czgit checkout main stable", main, "echo base > a", "echo base > b",
         "czgit add a b", "czgit commit -m base", "czgit branch rx main", "czgit worktree add agent rx",
         rx, "echo upstream > a", "echo upstream > b", "echo shared > u", "czgit add a b u",
         "czgit commit -m upstream", main, "echo initial > z", "czgit add z", "czgit commit -m first",
         "echo local > a", "czgit add a", "czgit commit -m timing", "echo local > b", "czgit add b",
         "czgit commit -m retry", "echo final > z", "czgit add z", "czgit commit -m last", "echo safe > note")
    original = stable()
    before = state()
    assert before[0] == {"main": -6, "rx": -2}
    log = boot(main, "echo dirty > z", "czgit rebase rx", "echo final > z",
               "czgit rebase rx", "czgit worktree remove stable", "czgit resolve", "czgit resolve theirs", "czgit rebase --continue")
    assert "Finish or abort czgit resolve first" in log
    assert "stash local changes" in log and "2/4" in log and "3/4" in log and "Conflict: b" in log
    assert stable() == original and state() == before
    log = boot(main, "czgit rebase --abort", "czgit rebase rx", "czgit rebase --skip",
               "czgit resolve ours", "czgit resolve undo", "czgit rebase --abort")
    assert log.count("Aborted") == 2 and "Skipped" in log
    assert stable() == original and state() == before
    print("abort, skip, undo and dirty guard passed")

    ui = ["RIGHT","RIGHT"] + ["DOWN"]*4 + ["rebase-menu.png","RIGHT"] + ["DOWN"]*6
    ui += ["rebase-target.png", "RIGHT", "sleep 0.5", "ENTER", "sleep 1", "rebase-conflict.png",
           "RIGHT", "DOWN", "RIGHT", "sleep 1", "rebase-next.png", "RIGHT", "rebase-options.png"]
    boot(main, ui=ui)
    assert stable() == original and state() == before
    log = boot(main, "czgit resolve", "czgit resolve edit custom", "czgit rebase --continue", "czgit fsck",
               "czgit rebase rx", "czgit gc", "czgit log")
    assert "3/4" in log and "4 applied" in log and "Already up to date" in log and "fsck: OK" in log
    assert stable() == {**original, "b": b"custom\n", "u": b"shared\n"}
    assert read("wt/agent/a") == read("wt/agent/b") == b"upstream\n"
    tips, rows = state()
    assert tips == {"main": -10, "rx": -2}
    assert rows[:4] == [(-10,-9,"last"), (-9,-8,"retry"), (-8,-7,"timing"), (-7,-2,"first")]
    assert rows[4:] == before[1]
    print("GUI rebase, resolution across boots, replay order, GC grace passed")

    log = boot(rx, "czgit rebase main", "czgit fsck")
    assert "Fast-forward" in log and read("wt/agent/b") == b"custom\n"
    assert state()[0] == {"main": -10, "rx": -10}
    log = boot(rx, "echo same > c", "echo upstream > b", "czgit add b c", "czgit commit -m advance",
               main, "echo same > c", "czgit add c", "czgit commit -m duplicate",
               "echo other > b", "echo unique > d", "czgit add b d", "czgit commit -m conflict",
               "echo extra > e", "czgit add e", "czgit commit -m extra",
               "czgit rebase rx", "czgit rebase --skip", "czgit rebase --continue", "czgit fsck")
    assert "1 applied, 2 skipped" in log and "fsck: OK" in log
    assert stable()["b"] == b"upstream\n" and "d" not in stable() and stable()["e"] == b"extra\n"
    assert state()[1][0] == (-15,-11,"extra")
    print("fast-forward, duplicate patch and whole-commit skip passed")

    # Two independent files in a clean linear replay. An untracked
    # obstruction must not publish even the first new commit.
    boot(rx, "echo radio > x", "czgit add x", "czgit commit -m radio", main,
         "echo scratch > x", "echo sensor > sensor", "czgit add sensor")
    log = boot(main, "czgit rebase rx", "czgit commit -m sensor", "czgit rebase rx")
    assert "staged changes first" in log and "Local change:" in log
    assert read("wt/stable/x") == b"scratch\n" and state()[0]["main"] == -17
    log = boot(main, "rm x", "czgit rebase rx", "czgit fsck")
    assert "2 applied" in log and read("wt/stable/x") == b"radio\n"
    assert state()[1][:2] == [(-19,-18,"sensor"),(-18,-16,"extra")]
    boot(main, "czgit branch side main", "echo left > left", "czgit add left", "czgit commit -m left",
         rx, "echo right > right", "czgit add right", "czgit commit -m right", main, "czgit merge rx",
         rx, "echo next > next", "czgit add next", "czgit commit -m next")
    prior = state()
    files = stable()
    log = boot(main, "czgit rebase rx", "czgit fsck")
    assert "Cannot rebase across a merge commit" in log and "fsck: OK" in log
    assert prior == state() and stable() == files
    print("clean replay, staged and untracked guards, merge refusal passed")
