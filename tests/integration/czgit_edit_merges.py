"""QEMU: interactive graph rebase across worktrees and boots."""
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
         rx, *commit("r","radio"), main, *commit("t","timing"), rx, *commit("s","signal"),
         *commit("f","validate"), main, "czgit merge rx", *commit("z","tail"))
    before, rows = graph()
    files = stable()
    assert before == {"main": -9, "rx": -7, "up": -2}, before
    edit = "czgit rebase --edit-todo"
    log = boot(main, "czgit rebase -i --rebase-merges up", edit+" move 2 3", edit+" squash 3",
               edit+" drop 6", edit+" move 7 5", "czgit rebase --abort")
    assert log.count("Cannot cross a fork or merge") == 3 and "First kept row" in log and "Aborted" in log
    assert graph() == (before,rows) and stable() == files
    menu = ["RIGHT","DOWN","RIGHT"]
    ui = ["RIGHT","RIGHT"] + ["DOWN"]*7 + ["RIGHT"] + ["DOWN"]*9 + ["edit-graph-menu.png"]
    ui += ["RIGHT","sleep 0.6","edit-graph-start.png"] + ["DOWN"]*4
    ui += ["RIGHT","RIGHT","sleep 0.6","RIGHT","DOWN","DOWN","edit-graph-action.png",
           "RIGHT","sleep 0.6","edit-graph-fold.png","DOWN","DOWN","sleep 0.5","edit-graph-merge.png"]
    boot(main, ui=ui)
    db = snapshot()
    plan = db.execute("SELECT action,title FROM steps JOIN revisions USING(oid) WHERE pos>0 ORDER BY pos").fetchall()
    assert plan[2:5] == [("pick","radio"),("squash","validate"),("pick","signal")], plan
    db.close()
    assert graph() == (before,rows) and stable() == files
    ui = menu + ["RIGHT","sleep 0.5"] + ["DOWN"]*7
    ui += ["RIGHT","sleep 0.5","ENTER","sleep 1.5","edit-graph-done.png"]
    log = boot(main, edit+" reword 6 integrate", edit, ui=ui)
    assert "merge 2+5" in log
    tips, after = graph()
    assert tips == {**before,"main":-15}, tips
    assert [after[i][:3] for i in range(-10,-16,-1)] == [
        (-2,None,"left"),(-10,None,"timing"),(-2,None,"radio"),(-12,None,"signal"),
        (-11,-13,"integrate"),(-14,None,"tail")], after
    assert after[-12][3] == rows[-4][3] and after[-10][3] == rows[-3][3]
    db = snapshot()
    assert db.execute("select message from revisions where id=-12").fetchone()==("radio\n\nvalidate",)
    assert not db.execute("select * from pending").fetchall()
    db.close()
    assert stable() == {**files, "u": b"gpio\n"}
    assert read("wt/agent/f") == b"validate\n"
    print("GUI reorder, squash, merge reword, boundaries, lanes, restart and parent order passed")

    # Rebuild a manually resolved merge. Its old result must not silently
    # stand in for a new three-way merge. Pin both refs over a reboot.
    side = "cd /sd/wt/side"
    log = boot(main, "czgit branch cut main", "czgit branch side main", "czgit worktree add side side",
               *commit("a","ours"), side, *commit("a","theirs"), main, "czgit merge side",
               "czgit resolve edit previous", "czgit resolve --continue", *commit("k","final"),
               up, *commit("v","version"))
    before, rows = graph()
    files = stable()
    assert files["a"] == b"previous\n"
    cmd = "czgit rebase -i --rebase-merges --onto up cut"
    log = boot(main, cmd, "czgit rebase --continue", "czgit resolve", "czgit rebase --abort", cmd, "czgit rebase --continue")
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
    assert stable() == {"a": b"combined\n","u": b"gpio\n","v": b"version\n","k": b"final\n"}
    print("merge conflict, abort, pinned --onto, reboot, resolution and post-merge replay passed")

    # Rewording a merge with unchanged parents preserves the previous hand edit.
    files = stable()
    log = boot(main, "czgit rebase -i -r HEAD~3", edit+" reword 3 merged", "czgit rebase --continue",
               "czgit fsck")
    assert "Conflict:" not in log and "fsck: OK" in log
    tips, after = graph()
    assert after[after[tips["main"]][0]][:3] == (p,m,"merged") and stable()==files
    print("reword retained resolved merge tree")
