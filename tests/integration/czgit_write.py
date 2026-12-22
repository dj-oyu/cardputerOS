"""Exercise native SD commits and compare the resulting patches across boots."""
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
shots = build / "git-shots"
shots.mkdir(exist_ok=True)


def boot(steps):
    if checkout.virtual:
        uploads = [step for c in checkout.commands([]) for step in [f"serial {c}\\n", "sleep 1"]]
        steps = uploads + [s.replace("/sd/wt/", "/wt/").replace(" wt/", " /wt/") for s in steps]
    run = "wait boot complete; sleep 1; " + "; ".join(steps) + "; sleep 0.6"
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                             "--sd", card, "--timeout", "45", "--run", run],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    output = result.stdout.decode(errors="replace").replace("\r", "")
    print(output[output.find("boot complete"):][-1700:])
    result.check_returncode()
    return output


def snapshot(n):
    path = root / f"saved-{n}.db"
    subprocess.run(["mcopy", "-i", f"{card}@@1048576", "::" + checkout.db, path], check=True)
    db = sqlite3.connect(path)
    assert db.execute("pragma integrity_check").fetchone() == ("ok",)
    return db


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    card = root / "work.img"
    source = root / "radio.c"
    (root / "empty").write_bytes(b"")
    (root / "binary").write_bytes(b"\x00abc")
    (root / "notes").write_bytes(b"line\n" * 850 + b"tail")
    source.write_bytes(b"start();\nwait_rx();\nstop();\n")
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                    "--no-firmware", "-B", build, "-o", card,
                    "--extra", f"{build / 'apps' / 'czgit.app'}=apps/czgit.app",
                    "--extra", f"{root / 'empty'}=empty",
                    "--extra", f"{root / 'binary'}=binary",
                    "--extra", f"{root / 'notes'}=notes",
                    "--extra", f"{source}=src/sub/sample.c",
                    "--extra", f"{source}=radio.c"], check=True)
    boot([r"serial app czgit\n", "sleep 1.5", "key ENTER", "sleep 0.3", "key ENTER",
          "sleep 0.6", "key RIGHT", "key DOWN", "key DOWN", "sleep 0.3",
          f"shot {shots}/actions.png", "key ENTER", "sleep 0.3", "type radio.c", "key ENTER",
          "sleep 0.3", "type initial", "key ENTER", "sleep 0.3", "key ENTER", "sleep 0.7",
          f"shot {shots}/initial.png", "key RIGHT", "key DOWN", "key DOWN", "key DOWN",
          "key ENTER", "sleep 0.3", "type rx", "key ENTER", "sleep 0.3", "key ENTER",
          "sleep 0.7", f"shot {shots}/branches.png", "key HOME", "sleep 0.5",
          r"serial czgit branch\n"])
    db = snapshot(1)
    assert db.execute("SELECT count(*) FROM revisions").fetchone()[0] == 2
    assert dict(db.execute("SELECT name,rev FROM tips")) == {"main": -1, "rx": -1}
    db.close()
    source.write_bytes(b"start();\nwait_rx(100);\nstop();\n")
    subprocess.run(["mcopy", "-o", "-i", f"{card}@@1048576", source, "::radio.c"], check=True)
    log = boot([r"serial czgit commit rx radio.c timeout fix\n", "sleep 1.4",
                r"serial czgit commit rx radio.c duplicate\n", "sleep 0.5",
                r"serial czgit branch rx main\n", "sleep 0.5",
                r"serial czgit commit main missing.c failed\n", "sleep 0.5",
                r"serial czgit diff main rx\n", "sleep 0.5",
                r"serial czgit init\n", "sleep 0.5", r"serial app czgit\n", "sleep 0.8",
                "key RIGHT", "key RIGHT", "key RIGHT", "key RIGHT", "key RIGHT",
                "sleep 0.5", f"shot {shots}/native-diff.png", "key HOME"])
    for expected in ["No changes", "Cannot create branch", "Cannot open source",
                     "Database already exists", "-wait_rx();\n+wait_rx(100);"]:
        assert expected in log, expected
    db = snapshot(2)
    assert db.execute("SELECT count(*) FROM revisions").fetchone()[0] == 3
    assert dict(db.execute("SELECT name,rev FROM tips")) == {"main": -1, "rx": -2}
    assert db.execute("SELECT count(*) FROM blobs").fetchone()[0] == 2
    db.close()
    log = boot([r"serial czgit diff rx main\n", "sleep 1.4",
                r"serial czgit rm rx radio.c remove\n", "sleep 0.6",
                r"serial czgit diff main rx\n", "sleep 0.5",
                r"serial czgit commit rx empty empty\n", "sleep 0.5",
                r"serial czgit commit rx binary binary\n", "sleep 0.5",
                r"serial czgit commit rx notes notes\n", "sleep 0.5",
                r"serial czgit diff main rx\n", "sleep 1"])
    assert "-wait_rx(100);\n+wait_rx();" in log and "deleted file mode" in log
    assert "Binary files differ" in log and "new file mode" in log and "a/empty b/empty" in log
    assert log.count("+line\n") == 850 and "+tail\n\\ No newline at end of file" in log
    db = snapshot(3)
    assert db.execute("SELECT count(*) FROM files WHERE rev=(SELECT rev FROM tips WHERE name='rx')").fetchone() == (3,)
    db.close()
    assert subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::radio.c"]) == source.read_bytes()
    print("czgit: GUI init/commit/branch, CLI rollback, reverse and removal passed")

    def commands(*lines):
        return [step for i, line in enumerate(lines)
                for step in [f"serial czgit {line}\\n", "sleep 1.5" if i == 0 else "sleep 0.65"]]

    def contents(name):
        if checkout.virtual:
            tree, path = name.split("/", 1)
            db = sqlite3.connect(":memory:")
            db.deserialize(subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::" + checkout.db]))
            return checkout.files(lambda: db, tree)[path]
        return subprocess.check_output(["mtype", "-i", f"{card}@@1048576", f"::wt/{name}"])

    log = boot(commands("worktree add agent rx", "worktree add other rx", "branch trial main",
                        "worktree add ../escape trial", "worktree list") +
               [r"serial app czgit\n", "sleep 1", "key DOWN", "key RIGHT",
                "key DOWN", "key DOWN", "key DOWN", "key DOWN", "sleep 0.3",
                f"shot {shots}/checkout.png", "key ENTER", "sleep 0.4", "type stable",
                "key ENTER", "sleep 0.4", "key ENTER", "sleep 1",
                f"shot {shots}/worktrees.png", "key HOME"])
    assert "Branch already checked out" in log and "Use a worktree name" in log
    assert contents("agent/binary") == b"\x00abc" and contents("agent/empty") == b""
    assert contents("agent/notes") == (root / "notes").read_bytes()
    original = contents("stable/radio.c")
    assert original == b"start();\nwait_rx();\nstop();\n"
    db = snapshot(4)
    assert dict(db.execute("SELECT name,branch FROM worktrees")) == {"agent": "rx", "stable": "main"}
    db.close()

    def put(path):
        checkout.put(f"{card}@@1048576", source, path)

    put("stable/radio.c")
    put("agent/local")
    log = boot(commands("checkout trial stable", "worktree remove agent", "commit main wt/agent/local wrong",
                        "commit main wt/stable/radio.c timeout", "checkout trial stable",
                        "worktree list", "diff trial main"))
    assert log.count("Dirty worktree" if checkout.virtual else "Dirty or unreadable worktree") == 2
    assert "File outside branch worktree" in log and wt + "stable trial" in log
    assert "-wait_rx();\n+wait_rx(100);" in log
    assert contents("stable/radio.c") == original and contents("agent/local") == source.read_bytes()
    log = boot([r"serial cd /sd/wt/stable\n", "sleep 0.4"] +
               commands("checkout main", "checkout main", "commit rx /sd/wt/agent/local local",
                        "worktree remove agent", "worktree list"))
    assert log.count(wt + "stable main") == 3
    assert wt + "agent removed" in log and contents("stable/radio.c") == source.read_bytes()
    db = snapshot(5)
    assert dict(db.execute("SELECT name,branch FROM worktrees")) == {"stable": "main"}
    db.close()
    log = boot(commands("commit trial src/sub/sample.c nested", "checkout trial") +
               [r"serial app czgit\n", "sleep 1", "key RIGHT", "key DOWN", "key DOWN",
                "key DOWN", "key DOWN", "sleep 0.3", f"shot {shots}/remove-tree.png",
                "key ENTER", "sleep 0.5", "key ENTER", "sleep 1", "key HOME"])
    assert wt + "work trial" in log
    db = snapshot(6)
    assert dict(db.execute("SELECT name,branch FROM worktrees")) == {"stable": "main"}
    db.close()
    if not checkout.virtual:
        listing = subprocess.check_output(["mdir", "-i", f"{card}@@1048576", "-b", "::wt"])
        assert listing.lower().splitlines() == [b"::/wt/stable/"], listing
    print("czgit: independent trees, GUI checkout, dirty guards, clean switch and removal passed")
