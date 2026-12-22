"""Virtual worktrees through the real CardputerOS shell, QEMU + FAT."""
import argparse
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
parser.add_argument("--flat-db", type=Path, help="old czgit_tree_bench.py meter.db to verify in a separate image")
parser.add_argument("--packed-db", type=Path, action="append", help="packed czgit_tree_bench DB for hot-journal recovery (repeatable)")
args = parser.parse_args()
build = args.B


def boot(*commands):
    steps = ["wait boot complete", "sleep 1"]
    for i, command in enumerate(commands):
        steps += [f"serial {command}\\n", "sleep 1.2" if i == 0 else "sleep 0.5"]
    if commands[-1] == "czgit fsck":
        steps += ["wait fsck: OK", "sleep 0.25"]
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                             "--sd", card, "--timeout", "75", "--run", "; ".join(steps)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    output = result.stdout.decode(errors="replace").replace("\r", "")
    print(output[output.find("boot complete"):], flush=True)
    result.check_returncode()
    return output


def snapshot():
    path = root / "copy.db"
    path.write_bytes(subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::czvfs.db"]))
    db = sqlite3.connect(path)
    assert db.execute("PRAGMA integrity_check").fetchone() == ("ok",)
    return db


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    card = root / "test.img"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", build, "-o", card], check=True)
    log = boot("czgit init", "czgit checkout main perf", "cd /wt/perf", "echo A > a",
               "cat a", "czgit status --short", "czgit add a", "czgit commit -m first",
               "czgit branch old main", "echo B > a", "czgit add a", "echo C > a",
               "czgit status --short", "czgit diff", "czgit diff --cached", "czgit commit -m second",
               "czgit switch old", "cat a", "czgit worktree list", "echo B > a", "echo C > a")
    assert "MM a" in log and "Dirty worktree" in log and "+C" in log and "+B" in log
    # An idle PERSIST journal has an invalidated header. Boot the next
    # session with it still on the card, just as after an idle power loss.
    journal = subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::czvfs.db-journal"])
    assert 28 <= len(journal) <= 65536 and journal[:28] == bytes(28)
    with snapshot() as db:
        assert db.execute("PRAGMA page_size").fetchone() == (512,)
        assert db.execute("SELECT data FROM working JOIN blobs USING(hash)").fetchall() == [(b"C\n",)]
        assert db.execute("SELECT data FROM files JOIN blobs USING(hash) WHERE rev=-2").fetchone()==(b"B\n",)
    log = boot("cd /wt/perf","cat a","echo B > a", "wtstats reset", "czgit status --short",
               "czgit switch old", "czgit switch main", "czgit worktree add other old", "wtstats",
               "cat /wt/other/a", "echo D > a","czgit add a","echo B > a","czgit commit -m third",
               "cat a","czgit status --short","czgit fsck")
    assert "payload_read=0 payload_write=0 blob_queries=0 buffers=0" in log.split("czgit worktree add")[-1]
    assert "fsck: OK" in log
    with snapshot() as db:
        assert dict(db.execute("SELECT tree,data FROM working JOIN blobs USING(hash)"))=={"perf":b"B\n","other":b"A\n"}
        assert db.execute("SELECT data FROM files JOIN blobs USING(hash) WHERE rev=-3").fetchone()==(b"D\n",)
    log = boot("cd /wt/other", "mkdir src", "echo X > src/new", "echo Y >> src/new",
               "mv src/new src/file", "czgit add src/file missing", "czgit status --short",
               "czgit add src/file", "czgit commit -m nested", "rm a", "czgit add a",
               "czgit commit -m deleted", "czgit fsck", "cat /wt/perf/a")
    assert "?? src/file" in log and "fsck: OK" in log
    with snapshot() as db:
        rows = db.execute("SELECT tree,path,data FROM working JOIN blobs USING(hash) ORDER BY tree").fetchall()
        assert rows == [("other", "src/file", b"X\nY\n"), ("perf", "a", b"B\n")], rows
        assert db.execute("SELECT count(*) FROM staged").fetchone() == (0,)
    log = boot("cd /wt/other", "czgit diff old main", "czgit diff main old",
               "echo Z >> src/file", "czgit diff", "czgit diff", "czgit add src/file",
               "czgit diff --cached", "czgit diff --cached", "czgit restore --staged src/file",
               "echo X > src/file", "echo Y >> src/file", "czgit status --short")
    assert "czgit:" not in log and log.count("+Z") == 4, log[-1200:]
    assert "-D" in log and "+D" in log and "-X" in log and "+X" in log
    # Repeated whole-buffer editor saves must reuse space. Keep a staged
    # version and an independent worktree alive across replacement and GC.
    versions = [bytes([i]) * 65536 for i in range(1, 17)]
    for i, data in enumerate(versions):
        src = root / f"edit{i}"
        src.write_bytes(data)
        subprocess.run(["mcopy", "-i", f"{card}@@1048576", src, "::" + src.name], check=True)
    boot("cd /wt/perf", "cp /sd/edit0 draft", "czgit add draft",
         "cp /sd/edit1 /wt/other/keep", *[f"cp /sd/edit{i} draft" for i in range(1, 6)])
    with snapshot() as db:
        early = (root / "copy.db").stat().st_size
        assert db.execute("SELECT count(*) FROM blobs WHERE length(data)=65536").fetchone() == (3,)
    log = boot("cd /wt/perf", *[f"cp /sd/edit{i} draft" for i in range(6, 16)],
               "czgit gc --prune=now", "czgit fsck")
    assert "fsck: OK" in log
    with snapshot() as db:
        late = (root / "copy.db").stat().st_size
        assert late <= early + 32768, (early, late)
        assert db.execute("SELECT data FROM staged JOIN blobs USING(hash)").fetchone() == (versions[0],)
        assert set(db.execute("SELECT data FROM blobs WHERE length(data)=65536")) == {
            (versions[0],), (versions[1],), (versions[-1],)}
        assert db.execute("SELECT tree,path FROM working JOIN blobs USING(hash) WHERE data=?",
                          (versions[1],)).fetchall() == [("other", "keep")]
        print(f"64 KiB saves: DB after 6 saves {early}, after 16 and GC {late}")
    print("virtual checkout, staged versions, reboot, rename, delete and metadata-only operations passed")

if args.flat_db:
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        card = root / "legacy.img"
        subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                        "-B", build, "-o", card, "--extra", f"{args.flat_db}=czvfs.db"], check=True)
        log = boot("cd /wt/perf", "echo old > compat", "czgit add compat", "czgit commit -m compat",
                   "czgit gc", "czgit fsck")
        assert "fsck: OK" in log and "commit main" in log
        with snapshot() as db:
            assert db.execute("PRAGMA application_id").fetchone() == (1129994067,)
            assert db.execute("SELECT data FROM files JOIN blobs USING(hash) JOIN tips USING(rev) "
                              "WHERE name='main' AND path='compat'").fetchone() == (b"old\n",)
        print("old flat VFS format retained")

for packed_db in args.packed_db or []:
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        card = root / "recover.img"
        source = root / "source.db"
        original = packed_db.read_bytes()
        source.write_bytes(original)
        # Capture a hot rollback journal after a real cache spill, without
        # interrupting a host process or changing the supplied database.
        db = sqlite3.connect(source)
        page_size = db.execute("PRAGMA page_size").fetchone()[0]
        assert page_size in (512, 1024, 2048, 4096)
        assert db.execute("PRAGMA application_id").fetchone() == (1129994068,)
        db.executescript("PRAGMA journal_mode=DELETE; PRAGMA synchronous=FULL; PRAGMA cache_size=3;"
                         "BEGIN IMMEDIATE; UPDATE revisions SET title='lost';"
                         "UPDATE rope SET key=randomblob(32) WHERE bytes IS NOT NULL;"
                         "UPDATE rope SET bytes=zeroblob(n) WHERE bytes IS NOT NULL;")
        journal = (root / "source.db-journal").read_bytes()
        spilled = source.read_bytes()
        db.rollback()
        db.close()
        assert spilled != original and journal[:8] == bytes.fromhex("d9d505f920a163d7")
        (root / "dirty").write_bytes(spilled)
        (root / "undo").write_bytes(journal)
        subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                        "-B", build, "-o", card, "--extra", f"{root / 'dirty'}=czvfs.db",
                        "--extra", f"{root / 'undo'}=czvfs.db-journal"], check=True)
        log = boot("cd /wt/perf", "echo tail >> d0/code.c", "czgit add d0/code.c",
                   "czgit commit -m recovered", "czgit fsck")
        assert "czgit:" not in log and "commit main" in log and "fsck: OK" in log
        with snapshot() as db:
            assert db.execute("PRAGMA page_size").fetchone() == (page_size,)
            assert not db.execute("SELECT id FROM revisions WHERE title='lost'").fetchone()
            rows = db.execute("SELECT data FROM files JOIN blobs USING(hash) "
                              "WHERE path='d0/code.c' ORDER BY rev LIMIT 2").fetchall()
            assert rows[0][0] == rows[1][0] + b"tail\n"
        print(f"{page_size} B packed store recovered from hot journal and retained its page size")
