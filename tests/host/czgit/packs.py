"""Packs made by git, read by gitpack.c, written again and checked by git; then damaged ones."""
import hashlib
from pathlib import Path
import random
import subprocess
import sys
import tempfile

tool = sys.argv[1]
rnd = random.Random(7)


def run(*args, data=None, cwd=None):
    return subprocess.run(args, input=data, cwd=cwd, stdout=subprocess.PIPE, check=True).stdout


def seal(body):
    return body + hashlib.sha1(body).digest()


with tempfile.TemporaryDirectory() as tmp:
    repo = Path(tmp) / "repo"
    run("git", "init", "-q", "-b", "main", repo)
    git = ["git", "-C", repo, "-c", "user.name=T", "-c", "user.email=t@example.invalid", "-c", "commit.gpgsign=false"]
    lines = [f"line {i} {rnd.random()}" for i in range(4000)]
    for d in ("a", "a.b", "a-b"):
        (repo / d).mkdir()
        (repo / d / "x").write_text(d)
    (repo / "empty").write_bytes(b"")
    (repo / "noise").write_bytes(rnd.randbytes(200000))
    (repo / "zeros").write_bytes(bytes(3 << 20))
    for i in range(30):
        lines[rnd.randrange(len(lines))] = f"change {i}"
        lines.insert(rnd.randrange(len(lines)), "x" * rnd.randrange(300))
        (repo / "text").write_text("\n".join(lines))
        run(*git, "add", ".")
        run(*git, "commit", "-qm", f"c{i}")
    run(*git, "tag", "-a", "v1", "-m", "tag")
    names = run(*git, "rev-list", "--objects", "--all", "v1").decode()
    names = "\n".join(line.split()[0] for line in names.splitlines()) + "\n" + run(*git, "rev-parse", "v1").decode()
    want = sorted(set(run(*git, "cat-file", "--batch-check=%(objectname) %(objecttype) %(objectsize)",
                          data=names.encode()).decode().splitlines()))
    for flags in ([], ["--delta-base-offset"], ["--depth=1", "--window=0"], ["--delta-base-offset", "--depth=200"]):
        pack = Path(tmp) / "in.pack"
        pack.write_bytes(run(*git, "pack-objects", "-q", "--stdout", "--no-reuse-delta", *flags, data=names.encode()))
        got = sorted(run(tool, "list", pack).decode().splitlines())
        assert got == want, (flags, len(got), len(want))
        out = Path(tmp) / "out.pack"
        run(tool, "rewrite", pack, out)
        fresh = Path(tmp) / "fresh"
        run("git", "init", "-q", "--bare", fresh)
        run("git", "-C", fresh, "index-pack", "--strict", "--stdin", data=out.read_bytes())
        run("rm", "-rf", fresh)
        print(f"{len(got)} objects, {pack.stat().st_size} bytes {' '.join(flags)}")
    # Damage behind a valid checksum must give an error, never a crash.
    small = run(*git, "pack-objects", "-q", "--stdout", "--delta-base-offset", "--thin",
                data="\n".join(n.split()[0] for n in want if int(n.split()[2]) < 200000 and " blob " not in n).encode())
    body, errors = small[:-20], 0
    for i in range(400):
        bad = bytearray(body)
        if i % 4 == 0:
            del bad[rnd.randrange(len(bad)):]
        else:
            for _ in range(rnd.choice((1, 2, 8))):
                bad[rnd.randrange(len(bad))] = rnd.randrange(256)
        pack.write_bytes(seal(bytes(bad)))
        r = subprocess.run([tool, "list", pack], capture_output=True)
        assert r.returncode in (0, 1, 4), (r.returncode, r.stderr[-2000:])
        errors += r.returncode != 0
    pack.write_bytes(small[:-1] + b"\0")
    assert subprocess.run([tool, "list", pack], capture_output=True).returncode == 1
    print(f"{errors} of 400 damaged packs refused, no crash")
