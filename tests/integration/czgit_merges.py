"""QEMU: preserve both parents when rebasing merge graphs."""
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
    card = root / "merges.img"
    fat = f"{card}@@1048576"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-firmware", "--no-music",
                    "-B", build, "-o", card,
                    "--extra", f"{build / 'apps' / 'czgit.app'}=apps/czgit.app"], check=True)
    main, rx = "cd /sd/wt/stable", "cd /sd/wt/agent"
    up = "cd /sd/wt/bus"

    def commit(name, value):
        return [f"echo {value} > {name}", f"czgit add {name}", f"czgit commit -m {value}"]

    def graph():
        db = snapshot()
        result = (dict(db.execute("SELECT name,rev FROM tips")),
                  {i: (p, m, title, lane) for i, p, m, title, lane in db.execute(
                      "SELECT r.id,r.parent,m.parent,title,lane FROM revisions r LEFT JOIN merges m USING(id)")})
        assert not db.execute("SELECT * FROM staged").fetchall()
        db.close()
        return result

    boot("czgit init", "czgit checkout main stable", main, *commit("a","base"),
         "czgit branch rx main", "czgit worktree add agent rx", "czgit branch up main",
         "czgit worktree add bus up", up, *commit("u","gpio"), main, *commit("l","left"),
         rx, *commit("r","right"), main, "czgit merge rx", rx, *commit("s","signal"),
         main, *commit("t","timing"), "czgit merge rx", *commit("z","tail"))
    before, rows = graph()
    files = stable()
    assert before == {"main": -9, "rx": -6, "up": -2}, before
    log = boot(main, "czgit rebase up", "echo dirty > a", "czgit rebase -r up", "echo base > a")
    assert "Cannot rebase across a merge" in log and "stash local changes" in log
    assert graph() == (before,rows) and stable() == files
    ui = ["RIGHT","RIGHT"] + ["DOWN"]*7 + ["merges-base.png","RIGHT"]
    ui += ["DOWN"]*8 + ["merges-menu.png","RIGHT","sleep 0.5","ENTER","sleep 1","merges-done.png",
                       "RIGHT","RIGHT","DOWN","DOWN","merges-log.png"]
    boot(main, ui=ui)
    tips, after = graph()
    assert tips == {**before, "main": -16}, tips
    for old in range(-3,-10,-1):
        p, m, title, lane = rows[old]
        assert after[old-7] == (-2 if p == -1 else p-7, m-7 if m else None, title, lane), after
    assert stable() == {**files, "u": b"gpio\n"}
    assert read("wt/agent/s") == b"signal\n"
    log = boot(main, "czgit rebase --rebase-merges up", "czgit fsck", "czgit gc --prune=now", "czgit fsck")
    assert "Already up to date" in log and log.count("fsck: OK") == 2
    assert graph()[0] == tips
    print("GUI repeated merges, shared side history, dirty guard, no-op and pruning passed")

    # Rebuild a manually resolved merge. Its old result must not silently
    # stand in for a new three-way merge. Pin both refs over a reboot.
    side = "cd /sd/wt/side"
    log = boot(main, "czgit branch cut main", "czgit branch side main", "czgit worktree add side side",
               *commit("a","ours"), side, *commit("a","theirs"), main, "czgit merge side",
               "czgit resolve edit previous", "czgit resolve --continue", *commit("f","final"),
               up, *commit("v","version"))
    before, rows = graph()
    files = stable()
    assert files["a"] == b"previous\n"
    cmd = "czgit rebase --rebase-merges --onto up cut"
    log = boot(main, cmd, "czgit resolve", "czgit rebase --abort", cmd)
    assert "Conflict: a" in log and "Aborted" in log and "3/4 merge" in log
    assert stable() == files and graph() == (before,rows)
    log = boot(up, *commit("w","later"), main, "czgit gc --prune=now", "czgit resolve edit combined", "czgit rebase --continue",
               "czgit fsck")
    assert "1 merges rebuilt" in log and "fsck: OK" in log
    tips, after = graph()
    head = tips["main"]
    merge = after[head][0]
    assert after[head][2] == "final" and after[merge][2] == rows[rows[before["main"]][0]][2]
    p, m = after[merge][:2]
    assert (after[p][:3],after[m][:3]) == ((before["up"],None,"ours"),(before["up"],None,"theirs"))
    assert tips["side"] == before["side"] and tips["up"] != before["up"]
    assert stable() == {"a": b"combined\n","u": b"gpio\n","v": b"version\n","f": b"final\n"}
    print("merge conflict, abort, pinned --onto, reboot, resolution and post-merge replay passed")

    # rx forked before the upstream fork point. Its original tip is
    # retained by default, but explicitly moving cousins rewrites it.
    log = boot(main, "czgit merge rx", "czgit rebase -r up", "czgit resolve edit combined", "czgit rebase --continue", "czgit fsck")
    tips, after = graph()
    assert "fsck: OK" in log and after[tips["main"]][1] == tips["rx"], log[-1200:]
    log = boot(up, *commit("n","next"), main, "czgit rebase --rebase-merges=rebase-cousins up",
               "czgit resolve edit combined", "czgit rebase --continue", "czgit fsck")
    tips, after = graph()
    cousin = after[tips["main"]][1]
    assert "fsck: OK" in log and cousin != tips["rx"] and after[cousin][2] == "signal"
    assert after[after[cousin][0]][0] == tips["up"]
    assert stable()["n"] == b"next\n" and stable()["s"] == b"signal\n"
    print("default and explicit cousin handling passed")
