"""QEMU: three-way merges across worktrees and boots."""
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
    card = root / "merge.img"
    fat = f"{card}@@1048576"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-firmware", "--no-music",
                    "-B", build, "-o", card,
                    "--extra", f"{build / 'apps' / 'czgit.app'}=apps/czgit.app"], check=True)
    def put(name, data):
        src = root / "input"
        src.write_bytes(data)
        checkout.put(fat, src, name + "/a")

    main, rx = "cd /sd/wt/stable", "cd /sd/wt/agent"
    base = b"one\r\ntwo\r\nthree\r\nfour"
    ours = base.replace(b"one", b"ONE")
    theirs = base.replace(b"four", b"FOUR")
    both = ours.replace(b"four", b"FOUR")
    log = boot("czgit init", "czgit checkout main stable", main, "czgit commit --amend -m forbidden")
    assert "Cannot amend repository root" in log
    put("stable", base)
    boot(main, "czgit add a", "czgit commit -m base", "czgit branch rx main", "czgit worktree add agent rx")
    put("agent", theirs)
    put("stable", ours)
    menu = ["RIGHT","RIGHT","DOWN","RIGHT"] + ["DOWN"]*5
    ui = menu + ["merge-menu.png","RIGHT","sleep 0.5","merge.png","ENTER","sleep 1","merged.png","RIGHT","RIGHT","merge-graph.png"]
    log = boot(rx, "czgit add a", "czgit commit -m radio", main, "czgit add a", "czgit commit -m local",
               "czgit merge --ff-only rx", ui=ui)
    assert "Not a fast-forward" in log
    assert read("wt/stable/a") == both and read("wt/agent/a") == theirs
    db = snapshot()
    assert db.execute("SELECT r.id,r.parent,m.parent FROM revisions r JOIN merges m USING(id)").fetchall() == [(-4,-3,-2)]
    assert db.execute("PRAGMA user_version").fetchone() == (3,)
    db.close()
    log = boot(main, "czgit merge rx", "czgit revert rx", "czgit fsck")
    assert "Already up to date" in log and "fsck: OK" in log
    assert read("wt/stable/a") == ours
    local = ours.replace(b"two", b"private")
    put("stable", local)
    boot(main, "czgit cherry-pick rx")
    assert read("wt/stable/a") == both.replace(b"two", b"private")
    db = snapshot()
    assert db.execute("SELECT data FROM files JOIN blobs USING(hash) WHERE rev=-6").fetchone() == (both,)
    if checkout.virtual:
        # Only the live unstaged overlay may reference this private edit.
        assert db.execute("SELECT data FROM blobs WHERE instr(data,'private')").fetchall() == [
            (both.replace(b"two", b"private"),)]
        for table in ("files", "staged"):
            assert not db.execute(f"SELECT 1 FROM {table} JOIN blobs USING(hash) WHERE instr(data,'private')").fetchone()
    else:
        assert not db.execute("SELECT 1 FROM blobs WHERE instr(data,'private')").fetchone()
    db.close()
    put("stable", both)
    print("GUI merge, ancestry, CRLF, no final LF, revert and cherry-pick passed")

    # Re-merge after a second edit to the same line on the source.
    put("agent", theirs.replace(b"FOUR", b"IV"))
    merged = both.replace(b"FOUR", b"IV")
    log = boot(rx, "czgit add a", "czgit commit -m again", main, "czgit merge rx", "czgit log")
    assert read("wt/stable/a") == merged
    planned = merged.replace(b"two", b"stage")
    put("stable", planned)
    boot(main, "czgit add a")
    put("stable", merged.replace(b"two", b"work"))
    boot(main, "czgit stash")
    assert read("wt/stable/a") == merged
    later = merged.replace(b"three", b"insert\r\nthree")
    put("stable", later)
    boot(main, "czgit add a", "czgit commit -m later")
    dirty = later.replace(b"IV", b"unsaved")
    put("stable", dirty)
    log = boot(main, "czgit stash pop", "czgit status")
    assert "MM a" in log and read("wt/stable/a") == dirty.replace(b"two", b"work")
    db = snapshot()
    assert db.execute("SELECT data FROM staged JOIN blobs USING(hash)").fetchone() == (later.replace(b"two", b"stage"),)
    db.close()
    print("second-parent merge base and independent stash index/work merges passed")

    boot(main, "czgit stash", rx, "czgit merge main")
    assert read("wt/agent/a") == later
    put("agent", later.replace(b"two", b"radio"))
    conflict = later.replace(b"two", b"local")
    put("stable", conflict)
    log = boot(rx, "czgit add a", "czgit commit -m radio2", main, "czgit add a", "czgit commit -m local2",
               "czgit merge rx", "czgit stash pop", "czgit cherry-pick rx", "czgit stash list", "czgit fsck")
    assert log.count("Conflict: a") == 3 and "stash@{0}" in log and "fsck: OK" in log
    assert read("wt/stable/a") == conflict
    db = snapshot()
    assert db.execute("SELECT count(*) FROM merges").fetchone() == (2,)
    assert db.execute("SELECT count(*) FROM staged").fetchone() == (0,)
    db.close()
    log = boot(rx, "czgit revert HEAD", main, "czgit merge rx", "czgit worktree remove agent",
               "czgit branch -d rx", "czgit gc --prune=now", "czgit fsck",
               "czgit filter-repo --path a --invert-paths --force", "czgit fsck")
    assert log.count("fsck: OK") == 2
    db = snapshot()
    assert db.execute("SELECT count(*) FROM merges").fetchone() == (3,)
    assert db.execute("SELECT name FROM tips").fetchall() == [("main",)]
    assert db.execute("SELECT count(*) FROM files").fetchone() == (0,)
    db.close()
    print("overlap rollback, empty merge, branch deletion, GC and filter passed")

    # The filtered tree is empty, so reuse it for an independent pair.
    put("stable", b"a\nb\nc\nd\ne\nf\n")
    boot(main, "czgit add a", "czgit commit -m letters", "czgit branch test main",
         "czgit worktree add agent test")
    put("stable", b"A\nB\nc\ne\nf\n")
    put("agent", b"a\nB\nC\nd\ne\nextra\nf\n")
    log = boot(main, "czgit add a", "czgit commit -m left", rx, "czgit add a", "czgit commit -m right",
               main, "czgit merge test")
    assert read("wt/stable/a") == b"A\nB\nC\ne\nextra\nf\n"
    boot(rx, "czgit merge --ff-only main")
    assert read("wt/agent/a") == read("wt/stable/a")
    put("stable", b"A\nB\nC\ne\nextra\nf\n\0mine\n")
    put("agent", b"other\0\nB\nC\ne\nextra\nf\n")
    log = boot(main, "czgit add a", "czgit commit -m binary1", rx, "czgit add a", "czgit commit -m binary2",
               main, "czgit merge test", "czgit fsck")
    assert "Conflict: a" in log and "fsck: OK" in log
    assert read("wt/stable/a") == b"A\nB\nC\ne\nextra\nf\n\0mine\n"
    print("shared edit, deletion, insertion, second-parent FF and binary refusal passed")
