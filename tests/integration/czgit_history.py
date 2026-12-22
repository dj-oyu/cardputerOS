"""QEMU: history windows, branch lifecycle and path removal on disposable FAT."""
import argparse
from pathlib import Path
import re
import sqlite3
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
build = parser.parse_args().B
shots = build / "git-shots"
shots.mkdir(exist_ok=True)


def boot(commands, ui=()):
    steps = ["wait boot complete", "sleep 1"]
    for i, cmd in enumerate(commands):
        steps += [f"serial {cmd}\\n", "sleep 1.5" if not i else "sleep 0.35"]
    if ui:
        steps += [r"serial app czgit\n", "sleep 1"]
        for key in ui:
            if key.endswith(".png"):
                steps += ["sleep 0.5", f"shot {shots}/{key}"]
            elif key.startswith(("type ", "sleep ")):
                steps.append(key)
            else:
                steps.append(f"key {key}")
        steps += ["key HOME", "sleep 0.5"]
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                             "--sd", card, "--timeout", "90", "--run", "; ".join(steps)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    text = result.stdout.decode(errors="replace").replace("\r", "")
    print(text[-1550:])
    result.check_returncode()
    return text


def read(path):
    return subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::" + path])


def snapshot(name):
    dbfile = root / name
    dbfile.write_bytes(read("czgit.db"))
    db = sqlite3.connect(dbfile)
    assert db.execute("pragma integrity_check").fetchone() == ("ok",)
    return db


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    card = root / "history.img"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                    "--no-firmware", "-B", build, "-o", card,
                    "--extra", f"{build / 'apps' / 'czgit.app'}=apps/czgit.app"], check=True)
    commands = ["czgit init", "echo baseline > a", "czgit commit main a baseline",
                "czgit branch topic main", "echo UNIQUE_FIXTURE_BYTES > private",
                "czgit commit topic private private1", "echo common > kept",
                "czgit commit topic kept public", "echo common > private",
                "czgit commit topic private private2", "czgit rm topic private remove"]
    for i in range(32):
        commands += [f"echo v{i} > a", f"czgit commit topic a change{i}"]
    boot(commands)
    db = snapshot("before.db")
    before = dict(db.execute("SELECT id,oid FROM revisions"))
    assert len(before) == 38, len(before)
    db.close()
    old = before[-2][:10]
    log = boot(["czgit log", f"czgit show {old}", f"czgit diff main {old}",
                f"czgit branch archived {old}", "czgit branch -d archived",
                "czgit branch -m topic main", "czgit branch -m topic review",
                "czgit branch -d review", "czgit filter-repo --path private --invert-paths"],
               ["RIGHT", "RIGHT", "RIGHT", "RIGHT"] + ["DOWN"] * 20 +
               ["deep.png", "RIGHT", "deep-diff.png", "LEFT", "LEFT", "LEFT", "LEFT"] +
               ["DOWN"] * 5 + ["manage.png"])
    assert len(re.findall(r"[a-f0-9]{10} \d{4}-\d\d-\d\d \d\d:\d\d ", log)) == 38
    assert "private1" in log and "+UNIQUE_FIXTURE_BYTES" in log and "deleted archived" in log
    assert "name taken" in log and "renamed topic to review" in log and "Not merged" in log
    assert "Dry run private: entries=3 staged=0 rewrite=36 purge=1 shared=1" in log
    db = snapshot("preview.db")
    assert dict(db.execute("SELECT id,oid FROM revisions")) == before
    db.close()
    log = boot(["czgit checkout review agent", "cd wt/agent", "echo pending > other",
                "czgit add other", "czgit branch -m review next", "czgit branch -D next",
                "czgit status", "echo staged > private", "czgit add private",
                "czgit filter-repo --invert-paths --path ../private --force",
                "czgit filter-repo --invert-paths --path private --force",
                f"czgit show {old}", "czgit status"])
    assert "Branch checked out" in log and "A  other" in log and "literal relative" in log
    assert "Filtered private: entries=3 staged=1 rewrite=36 purge=2 shared=1" in log
    assert "unknown or ambiguous ref" in log and "?? private" in log
    assert read("wt/agent/private") == b"staged\n"
    assert b"UNIQUE_FIXTURE_BYTES" not in read("czgit.db")
    db = snapshot("after.db")
    after = dict(db.execute("SELECT id,oid FROM revisions"))
    assert len(after) == len(before)
    assert all((before[k] == after[k]) == (k >= -1) for k in before)
    assert db.execute("SELECT count(*) FROM files WHERE path='private'").fetchone() == (0,)
    assert db.execute("SELECT count(*) FROM blobs WHERE data=?", (b"common\n",)).fetchone() == (1,)
    assert db.execute("SELECT branch,path FROM staged").fetchall() == [("next", "other")]
    assert db.execute("SELECT branch FROM worktrees").fetchone() == ("next",)
    db.close()
    log = boot(["czgit branch -d main", "czgit branch fork next",
                "czgit branch -D fork", "czgit diff " + after[-2][:10] + " next",
                "czgit filter-repo --path private --invert-paths"])
    assert "deleted main" in log and "deleted fork" in log and "+v31" in log
    assert "entries=0 staged=0 rewrite=0" in log
    print("czgit: deep log, comparison, branch lifecycle, filter preview, shared blobs and rewritten IDs passed")

    boot(["czgit branch aaa next"],
         ["RIGHT"] + ["DOWN"] * 5 + ["ENTER", "sleep 0.4", "type demo", "ENTER",
          "sleep 0.4", "ENTER", "sleep 0.8", "renamed.png", "RIGHT"] + ["DOWN"] * 6 +
         ["ENTER", "sleep 0.4", "ENTER", "sleep 0.8", "deleted.png"])
    db = snapshot("gui.db")
    assert db.execute("SELECT name FROM tips").fetchall() == [("next",)]
    db.close()

    # Fail halfway through rewriting IDs, after tree rows and blobs are removed.
    # Only a copy of the disposable guest DB gets the fault-injection trigger.
    db = sqlite3.connect(root / "gui.db")
    db.execute("""CREATE TRIGGER fail_rewrite BEFORE UPDATE OF oid ON revisions
                  WHEN old.id=-10 BEGIN SELECT RAISE(ABORT,'test rollback'); END""")
    db.commit()
    db.close()
    subprocess.run(["mcopy", "-o", "-i", f"{card}@@1048576", root / "gui.db", "::czgit.db"], check=True)
    log = boot(["czgit filter-repo --path kept --invert-paths --force"])
    assert "History filter failed" in log
    db = snapshot("rollback.db")
    assert dict(db.execute("SELECT id,oid FROM revisions")) == after
    assert db.execute("SELECT count(*) FROM files WHERE path='kept'").fetchone() == (35,)
    assert db.execute("SELECT count(*) FROM blobs WHERE data=?", (b"common\n",)).fetchone() == (1,)
    db.close()
    log = boot(["cd wt/agent", "mkdir scratch", "echo data > scratch/a",
                "echo note > scratchpad", "czgit add scratch/a scratchpad",
                "czgit filter-repo --path scratch/ --invert-paths --force", "czgit status"])
    assert "entries=0 staged=1" in log and "?? scratch/a" in log and "A  scratchpad" in log
    print("czgit: GUI rename/delete, transaction rollback and literal folder boundary passed")
