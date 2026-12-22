"""Exercise czgit maintenance against a disposable QEMU FAT image."""
import argparse
import random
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


def boot(*commands):
    commands = checkout.commands(commands)
    steps = ["wait boot complete", "sleep 1"]
    for i, cmd in enumerate(commands):
        steps.append(f"serial {cmd}\\n")
        if checkout.virtual and ("large.bin" in cmd or cmd == "czgit fsck" or cmd.startswith("cp ")):
            # A 240 KiB high-entropy fixture takes longer than one command
            # interval. A wait on "fsck:" may match an earlier check.
            steps.append("sleep 3")
        elif "--aggressive" in cmd and "--dry-run" not in cmd:
            steps += ["wait (VACUUM before=|VACUUM failed|GC failed|Not enough free space)", "sleep 0.3"]
        elif cmd == "czgit fsck" and i == len(commands)-1:
            steps += ["wait fsck:", "sleep 0.5"]
        else:
            steps.append("sleep 1.5" if i == 0 else "sleep 0.6")
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                             "--sd", card, "--timeout", "70", "--run", "; ".join(steps)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log = result.stdout.decode(errors="replace").replace("\r", "")
    print(log[log.find("boot complete"):])
    result.check_returncode()
    return log


def raw():
    return checkout.snapshot(fat)


def snapshot(name):
    file = root / name
    file.write_bytes(raw())
    db = sqlite3.connect(file)
    assert db.execute("pragma integrity_check").fetchone() == ("ok",)
    return db


def install(name):
    if checkout.virtual:
        subprocess.run(["mdel", "-i", fat, "::" + checkout.db + "-wal"], capture_output=True)
    subprocess.run(["mcopy", "-o", "-i", fat, root / name, "::" + checkout.db], check=True)


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    card = root / "gc.img"
    fat = f"{card}@@1048576"
    fixture = root / "large.bin"
    # Repeating 256 bytes deduplicates to one leaf. Use unique data so
    # deleting the revision actually releases pages for VACUUM to trim.
    fixture.write_bytes(random.Random(42).randbytes(245760))
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music",
                    "--no-firmware", "-B", build, "-o", card,
                    "--extra", f"{fixture}=large.bin",
                    "--extra", f"{build / 'apps' / 'czgit.app'}=apps/czgit.app"], check=True)
    log = boot("czgit init", "czgit fsck", "echo common > a", "czgit commit main a base",
               "czgit branch temp main", "czgit commit temp large.bin lost",
               "echo staged > b", "czgit commit temp b shared", "czgit branch -D temp",
               "echo current > a", "czgit commit main a live", "czgit checkout main stable",
               "cd wt/stable", "echo staged > b", "czgit add b", "czgit count-objects",
               "czgit gc --dry-run", "czgit fsck")
    assert log.count("fsck: OK") == 2
    assert "Dry run commits=0 blobs=0" in log and "protected_tips=1" in log
    before = raw()
    db = snapshot("fresh.db")
    ids = dict(db.execute("select id,oid from revisions"))
    assert len(ids) == 5
    db.close()
    log = boot("czgit gc --prune=now --dry-run", "czgit count-objects", "czgit fsck")
    assert "Dry run commits=2 blobs=1 payload=245760" in log
    assert raw() == before
    log = boot("czgit gc", f"czgit branch rescue {ids[-3][:10]}", "czgit gc --dry-run --prune=now",
               "czgit branch -D rescue", "czgit gc --dry-run")
    assert "branch rescue " in log and log.count("Dry run commits=0") == 2
    db = snapshot("aged.db")
    # Model a tip lost more than two weeks ago without changing any clock.
    db.execute("UPDATE gc_age SET since=1609459200")
    db.commit()
    db.close()
    install("aged.db")
    log = boot("czgit gc --dry-run", "czgit gc", "czgit count-objects", "czgit log", "czgit fsck")
    assert "Dry run commits=2 blobs=1" in log and "Pruned commits=2 blobs=1" in log
    assert "fsck: OK" in log and ids[-4][:10] in log and ids[-1][:10] in log
    assert ids[-3][:10] not in log and "reusable=" in log
    size = len(raw())
    log = boot("czgit gc --aggressive", "czgit fsck", "czgit count-objects")
    assert "VACUUM before=" in log and "fsck: OK" in log
    assert len(raw()) < size
    packed_size = len(raw())
    listing = subprocess.check_output(["mdir", "-i", fat, "-b", "::/"])
    assert b"czsqlite-" not in listing.lower()
    db = snapshot("packed.db")
    assert dict(db.execute("select id,oid from revisions")) == {k: ids[k] for k in [0, -1, -4]}
    assert db.execute("select count(*) from staged").fetchone() == (1,)
    assert db.execute("select count(*) from blobs").fetchone() == (3,)
    if checkout.virtual:
        assert db.execute("SELECT count(*) FROM rope").fetchone() == (0,)
    db.close()
    log = boot("cd wt/stable", "czgit commit -m after", "czgit log", "czgit fsck")
    assert "commit main" in log and "fsck: OK" in log
    # Inject a write failure after revision removal and check atomicity.
    log = boot("czgit branch tmp main", "czgit commit tmp large.bin disposable",
               "czgit branch -D tmp")
    assert "deleted tmp" in log
    db = snapshot("inject.db")
    table = "payload" if checkout.virtual else "blobs"
    db.execute(f"""CREATE TRIGGER abort_gc BEFORE DELETE ON {table}
                  BEGIN SELECT RAISE(ABORT,'test rollback'); END""")
    db.commit()
    db.close()
    install("inject.db")
    assert "GC failed" in boot("czgit gc --prune=now")
    db = snapshot("retry.db")
    assert db.execute("SELECT count(*) FROM revisions WHERE title='disposable'").fetchone() == (1,)
    db.execute("DROP TRIGGER abort_gc")
    db.commit()
    db.close()
    install("retry.db")
    for i in range(3):
        large = root / f"keep{i}"
        large.write_bytes(bytes([i + 1]) * 229376)
        checkout.put(fat, large, f"stable/keep{i}")
    log = boot("cd wt/stable", "czgit add keep0 keep1 keep2", "czgit commit -m retained",
               "czgit gc --aggressive --dry-run", "czgit gc --aggressive --prune=now", "czgit fsck")
    assert "Dry run commits=0" in log and "Pruned commits=1 blobs=1" in log
    assert "VACUUM before=" in log and "fsck: OK" in log
    db = snapshot("bad.db")
    assert db.execute("SELECT count(*) FROM blobs WHERE length(data)=229376").fetchone() == (3,)
    if checkout.virtual:
        assert db.execute("SELECT sum(length(bytes)) FROM rope").fetchone()[0] < 3 * 8192
    assert not db.execute("SELECT id FROM revisions WHERE title='disposable'").fetchall()
    db.execute(f"update {table} set data=x'01' where hash=(select min(hash) from {table} where data is not null)")
    db.commit()
    db.close()
    install("bad.db")
    assert "blob hash or size mismatch" in boot("czgit fsck")
    db = snapshot("broken.db")
    db.execute("update tips set rev=-12345")
    db.commit()
    db.close()
    install("broken.db")
    prior = raw()
    log = boot("czgit fsck", "czgit gc --prune=now")
    assert log.count("broken tip") == 2 and raw() == prior
    print(f"czgit: grace, dry-run, rollback, sparse history, staged data, large files, fsck passed. VACUUM {size} -> {packed_size} bytes")
