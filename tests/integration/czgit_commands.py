"""QEMU: local commands and PC Git interoperability."""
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
        steps += [f"serial {cmd}\\n", "sleep 1.5" if i == 0 else "sleep 0.8"]
    if ui:
        steps += [r"serial app czgit\n", "sleep 1"]
        for key in ui:
            if key.endswith(".png"):
                steps += ["sleep 0.8", f"shot {shots}/{key}"]
            elif key.startswith("sleep "):
                steps.append(key)
            else:
                steps.append(f"key {key}")
        steps += ["key HOME", "sleep 0.8"]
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
    card = root / "commands.img"
    fat = f"{card}@@1048576"
    subprocess.run([sys.executable, "tools/mkimage.py", "--emu", "--no-firmware", "--no-music",
                    "-B", build, "-o", card,
                    "--extra", f"{build / 'apps' / 'czgit.app'}=apps/czgit.app"], check=True)
    main, rx = "cd /sd/wt/stable", "cd /sd/wt/agent"
    def checked(*cmd):
        log=boot(main,*cmd)
        assert "czgit:" not in log,log[-1300:]
        return log

    def head():
        db=snapshot()
        row=db.execute("select rev from tips where name='main'").fetchone()[0]
        db.close()
        return row

    boot("czgit init","czgit checkout main stable",main,"echo first > a","czgit add a",
         "czgit commit -m one","czgit tag v1","echo second > b","czgit add b","czgit commit -m two",
         "echo third > c","czgit add c","czgit commit -m three","czgit tag v3")
    assert head()==-3
    log=checked("czgit tag","czgit describe --tags","czgit show v1","czgit grep -n first",
                "czgit blame a","czgit range-diff v1..v3 v1..HEAD~1","czgit reflog")
    assert "v3" in log and "a:1:first" in log and " 1 first" in log and " = " in log and " < " in log
    print("tags, describe, grep, blame and range-diff passed")
    log=checked("czgit reset --soft HEAD~1","czgit status","czgit reflog")
    assert head()==-2 and stable()["c"]==b"third\n"
    db=snapshot()
    assert db.execute("select path from staged").fetchall()==[("c",)]
    db.close()
    checked("czgit reset --mixed","czgit clean -n")
    assert "c" in stable()
    checked("czgit clean -f","czgit reset --hard HEAD@{1}")
    assert head()==-3 and stable()["c"]==b"third\n"
    checked("echo dirty > a","czgit reset --hard","czgit tag -d v3","czgit describe")
    assert stable()["a"]==b"first\n"
    log=boot(main,"czgit clean","czgit mv a b","czgit mv ../a b")
    assert "Use clean -n" in log and stable()["b"]==b"second\n"
    checked("czgit mv a src/radio","czgit status","czgit commit -m moved","czgit tag v4")
    assert head()==-4 and read("wt/stable/src/radio")==b"first\n"
    print("reset modes, recovery, clean and mv passed")
    checked("czgit bisect start v4 v1")
    assert head()==-3
    log=checked("czgit bisect bad","czgit bisect good","czgit bisect log")
    assert "First bad" in log and head()==-3
    checked("czgit bisect reset","czgit fsck")
    assert head()==-4
    print("bisect and restore passed")
    log=checked("czgit archive -o /sd/code.tar HEAD","czgit bundle create /sd/code.bundle --all")
    import tarfile,io
    with tarfile.open(fileobj=io.BytesIO(read("code.tar"))) as tar:
        assert tar.extractfile("src/radio").read()==b"first\n"
    bundle=root/"code.bundle"
    bundle.write_bytes(read("code.bundle"))
    repo=root/"git"
    def git(*args):
        return subprocess.check_output(["git","-C",str(repo),*args])
    subprocess.run(["git","init","--object-format=sha256",repo],check=True)
    git("bundle","verify",bundle)
    git("fetch",bundle,"refs/heads/main:refs/heads/restored","refs/tags/*:refs/tags/*")
    git("fsck","--strict")
    assert git("show","restored:src/radio")==b"first\n"
    assert git("show","v1:a")==b"first\n"
    print("tar, SHA-256 bundle verification, fetch and fsck passed")

    # Keep an independent tag across pruning. Block a hard reset when a
    # target would overwrite a local untracked path. Reopen after reboot.
    checked("czgit reset --hard v1","czgit gc --prune=now","czgit fsck")
    assert head()==-1
    log=boot(main,"echo scratch > b","czgit reset --hard v4")
    assert "Untracked file" in log and head()==-1 and read("wt/stable/b")==b"scratch\n"
    log=boot(main,"echo b > .gitignore","czgit clean -fd")
    assert "Clean blocked" in log and read("wt/stable/b")==b"scratch\n"
    checked("rm .gitignore","czgit clean -f","czgit reset --hard v4")
    assert head()==-4
    log=boot(main,"czgit archive -o /sd/code.tar HEAD","czgit bundle create /sd/code.bundle --all")
    assert log.count("Use a new file") == 2
    assert bundle.read_bytes()==read("code.bundle")
    print("tag roots, obstruction, clean refusal and export collision passed")

    def put(path, data):
        file=root/"input"
        file.write_bytes(data)
        checkout.put(fat, file, "stable/" + path)

    lines=[f"needle-{i:03}\n".encode() for i in range(240)]
    put("long",b"".join(lines))
    checked("czgit add long","czgit commit -m lines")
    db=snapshot()
    first=db.execute("select substr(oid,1,10) from revisions where title='lines'").fetchone()[0]
    db.close()
    put("long",b"inserted\n"+b"".join(lines))
    log=checked("czgit add long","czgit commit -m before","czgit blame long","czgit grep needle")
    assert first+" 241 needle-239" in log and "long:241:needle-239" in log
    print("paged grep and line attribution after insertion passed")
    put("raw.bin",bytes(range(256))*300)
    checked("czgit add raw.bin","czgit commit -m binary","czgit bundle create /sd/single.bundle HEAD")
    bundle.write_bytes(read("single.bundle"))
    git("fetch",bundle,"refs/heads/main:refs/heads/next")
    git("fsck","--strict")
    assert git("show","next:raw.bin")==bytes(range(256))*300
    print("multi-block binary bundle passed")
