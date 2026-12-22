"""Local Git remote -> fresh SD -> guest edits -> bundle -> isolated review ref."""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from czgit_sync import git, prepare, receive

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
parser.add_argument("--format", choices=("sha1", "sha256"), default="sha1")
args = parser.parse_args()
build = args.B
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    pc, remote, folder = root/"pc", root/"remote", root/"transfer"
    for repo in (pc, remote):
        repo.mkdir()
        git(repo, "init", "-q", "-b", "main", "--object-format="+args.format,
            *(["--bare"] if repo == remote else []))
    git(pc, "config", "user.name", "Fixture")
    git(pc, "config", "user.email", "test@example.org")
    git(pc, "config", "commit.gpgsign", "false")
    git(pc, "config", "core.autocrlf", "false")
    (pc/"dir").mkdir()
    (pc/"dir"/"raw.bin").write_bytes(b"\0\1")
    (pc/"app.py").write_text("print(1)\n")
    git(pc, "add", ".")
    git(pc, "commit", "-qm", "Base")
    git(pc, "checkout", "-qb", "side")
    (pc/"extra").write_bytes(b"")
    git(pc, "add", ".")
    git(pc, "commit", "-qm", "Side")
    git(pc, "checkout", "-q", "main")
    git(pc, "merge", "--no-ff", "side", "-m", "Merge")
    git(pc, "remote", "add", "origin", remote)
    git(pc, "push", "origin", "main")
    git(pc, "fetch", "origin", "main")
    before = git(pc, "rev-parse", "HEAD")
    inbound = root/"input.bundle"
    git(pc, "bundle", "create", inbound, "main")
    prepare(inbound, "main", folder)
    prepare(pc, "FETCH_HEAD", root/"direct")
    assert (folder/"anchors.json").read_bytes() == (root/"direct"/"anchors.json").read_bytes()
    card = root/"sync.img"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-music", "--no-firmware",
                    "-B", build, "-o", card, "--extra", f"{build}/apps/czgit.app=apps/czgit.app",
                    "--extra", f"{folder}/czvfs.db=czvfs.db"], check=True)
    steps = ["wait boot complete", "sleep 1"]
    for cmd in ["czgit checkout main agent", "cd /wt/agent", "czgit rev-parse --abbrev-ref HEAD",
                "czgit status --porcelain=v2", "czgit branch test main", "czgit switch test",
                "czgit commit --amend -m revised", "czgit switch main", "echo print(42) > app.py", "python app.py",
                "czgit add app.py", "czgit diff --cached --stat", "czgit commit -m update",
                "czgit fsck", "czgit bundle create /sd/out.bundle --all"]:
        steps += [f"serial {cmd}\\n", "sleep 1.2"]
    log = subprocess.check_output([sys.executable, "tools/emu/czrun.py", "-k", build/"kernel8.img",
                                   "--sd", card, "--timeout", "55", "--run", "; ".join(steps)],
                                  stderr=subprocess.STDOUT).decode(errors="replace").replace("\r", "")
    print(log[log.find("boot complete"):])
    assert "fsck: OK" in log and "\n42\n" in log and "1 file changed" in log
    bundle = root/"result.bundle"
    bundle.write_bytes(subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::out.bundle"]))
    receive(pc, folder, bundle, "main", "review")
    assert git(pc, "rev-parse", "review^") == before == git(pc, "rev-parse", "HEAD")
    assert git(pc, "show", "review:app.py") == b"print(42)\n"
    assert git(pc, "show", "review:dir/raw.bin") == b"\0\1"
    assert git(pc, "diff", "--name-only", "HEAD", "review") == b"app.py\n"
    receive(pc, folder, bundle, "test", "revised")
    assert git(pc, "show", "-s", "--format=%P", "revised") == git(pc, "show", "-s", "--format=%P", "HEAD")
    assert git(pc, "show", "-s", "--format=%s", "revised").strip() == b"revised"
    try:
        receive(pc, folder, bundle, "test", "review")
    except FileExistsError:
        pass
    else:
        raise AssertionError("overwrote existing review ref")
    git(pc, "fsck", "--strict")
    git(pc, "push", "origin", "review")
    assert git(remote, "rev-parse", "review^") == before
    print(args.format, "local remote, merge, Python, review and bundle roundtrip passed")
