"""QEMU: interactive rebase and conflict resolution across worktrees and boots."""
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
            elif key.startswith(("sleep ", "type ")):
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
    card = root / "interactive.img"
    fat = f"{card}@@1048576"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-firmware", "--no-music",
                    "-B", build, "-o", card,
                    "--extra", f"{build / 'apps' / 'czgit.app'}=apps/czgit.app"], check=True)
    main, rx = "cd /sd/wt/stable", "cd /sd/wt/agent"
    def chain(branch="main"):
        db = snapshot()
        result = []
        at = db.execute("SELECT rev FROM tips WHERE name=?", (branch,)).fetchone()[0]
        while at is not None:
            at, msg = db.execute("SELECT parent,message FROM revisions WHERE id=?", (at,)).fetchone()
            result.append(msg)
        db.close()
        return result

    def add(path, title):
        return [f"echo {title} > {path}", f"czgit add {path}", f"czgit commit -m {title}"]

    todo = "czgit rebase --edit-todo"
    run = "czgit rebase --continue"
    cancel = "czgit rebase --abort"
    boot("czgit init", "czgit checkout main stable", main, *add("base", "common"),
         "czgit branch rx main", "czgit worktree add agent rx", rx, *add("radio", "upstream"),
         main, *add("old", "legacy"), "czgit branch cut main", *add("a", "one"),
         *add("b", "two"), *add("c", "three"), *add("d", "four"), *add("e", "five"), *add("f", "six"))
    original = stable()
    before = chain()
    log = boot(main, "czgit rebase -i HEAD~6", todo+" squash 1", todo+" move 6 1",
               todo+" squash 2", todo+" reword 1 renamed", todo+" fixup 3", todo+" drop 4")
    assert "6 pick" in log and "First kept row" in log and "renamed" in log
    assert chain() == before and stable() == original
    log = boot(main, todo, cancel, "czgit rebase -i --onto rx cut", todo+" move 6 1",
               todo+" squash 2", todo+" reword 1 renamed", todo+" fixup 3", todo+" drop 4", run, "czgit fsck")
    assert "Aborted" in log and "fsck: OK" in log and "Rebased main" in log
    assert chain() == ["five", "four", "renamed\n\none"] + chain("rx"), chain()
    assert stable() == {**{p:v for p,v in original.items() if p not in ("old","c")}, "radio": b"upstream\n"}
    print("interactive plan, HEAD~N, pagination, abort and --onto passed")

    # Replay a single change onto an older revision, excluding two commits.
    log = boot(main, "czgit rebase --onto rx HEAD~1", "czgit fsck")
    assert "1 applied" in log and chain() == ["five"] + chain("rx")
    assert stable() == {"base": b"common\n", "radio": b"upstream\n", "e": b"five\n"}
    print("plain --onto selected only the requested series")

    menu = ["RIGHT", "DOWN", "RIGHT"]
    ui = ["RIGHT","RIGHT","DOWN","DOWN","RIGHT"] + ["DOWN"]*7 + ["plan-base.png","RIGHT","sleep 0.5","plan.png",
        "RIGHT","DOWN","plan-move.png","RIGHT","sleep 0.5","plan-swap.png","RIGHT","DOWN","DOWN",
        "plan-actions.png","RIGHT","sleep 0.5","plan-fold.png"]
    boot(main,*add("led","blink"),*add("gps","track"),ui=ui)
    assert chain()[:2] == ["track","blink"]
    db=snapshot()
    assert db.execute("select action,title from steps join revisions using(oid) order by pos").fetchall() == [
        ("pick","track"),("squash","blink")]
    db.close()
    ui=menu+["RIGHT","sleep 0.5","RIGHT"]+["DOWN"]*4+["RIGHT","sleep 0.4","type combined",
        "ENTER","sleep 0.7","plan-title.png","DOWN","DOWN","RIGHT","sleep 0.5","ENTER","sleep 1","plan-done.png"]
    boot(main,ui=ui)
    assert chain()[0] == "combined\n\nblink", chain()
    assert read("wt/stable/gps")==b"track\n" and read("wt/stable/led")==b"blink\n"
    print("GUI move, squash, resume and reword passed")

    # Select a different base and boundary. Fail within a squash group,
    # then prove abort and resume preserve both the plan and worktree.
    boot(rx,*add("a","remote"), main, "czgit branch anchor main", *add("k","kept"), *add("a","local"))
    prior=chain()
    saved=stable()
    log=boot(main, "czgit rebase -i --onto rx anchor",todo+" squash 2",run,"czgit resolve")
    assert "Conflict: a" in log and "2/2" in log
    assert chain()==prior and stable()==saved
    log=boot(main,"czgit resolve theirs",cancel)
    assert "Aborted" in log and chain()==prior and stable()==saved
    log=boot(main,"czgit rebase -i --onto rx anchor",todo+" squash 2",run,"czgit resolve theirs")
    assert "Conflict: a" in log
    log=boot(main,run,"czgit fsck")
    assert "fsck: OK" in log and chain()==["kept\n\nlocal"]+chain("rx")
    assert stable()=={"base":b"common\n","radio":b"upstream\n","a":b"local\n","k":b"kept\n"}
    db=snapshot()
    for table in ("pending","steps","decisions","staged"):
        assert not db.execute("select * from "+table).fetchall()
    db.close()
    print("squash conflict, cancel, reboot and continuation passed")

    # Leaving every pick intact must not manufacture new revision IDs.
    boot(main,*add("t","alpha"),*add("v","beta"),*add("w","gamma"))
    db=snapshot()
    old=db.execute("select rev from tips where name='main'").fetchone()[0]
    db.close()
    log=boot(main,"czgit rebase -i HEAD~3",run)
    assert "Already up to date" in log
    db=snapshot()
    assert db.execute("select rev from tips where name='main'").fetchone()==(old,)
    db.close()
    log=boot(main,"czgit rebase -i HEAD~3",todo+" squash 3",run,"czgit fsck")
    db=snapshot()
    assert db.execute("select parent,message from revisions order by id limit 1").fetchone()==(old+2,"beta\n\ngamma")
    db.close()
    assert "fsck: OK" in log
    print("no-op and prefix reuse passed")
