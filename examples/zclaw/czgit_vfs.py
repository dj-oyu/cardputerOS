"""Bounded transport to a private CardputerOS /wt session. No host Git or SQL."""
import json
from pathlib import Path
import re
import subprocess
import sys
import uuid

from sync_strata_test import write

ID = r"[A-Za-z][A-Za-z0-9_-]{0,23}"
COMMAND = re.compile(rf"(?:status(?: --short)?|branch|rev-parse --abbrev-ref HEAD|"
                     rf"branch {ID} {ID}|switch {ID}|worktree (?:list|add {ID} {ID}))")


def command(line):
    line = " ".join(line.split()).removeprefix("git ")
    if not COMMAND.fullmatch(line):
        raise ValueError("git status --short / branch NAME BASE / switch NAME / worktree list / "
                         "worktree add TREE BRANCH。ステージには検証後にczgit_addを使用")
    return line


def transaction(build, scratch, job, data, source):
    card = scratch/"project.img"
    fat = f"{card}@@1048576"
    tree = data["tree"]
    if not re.fullmatch(ID,tree):
        raise ValueError("Invalid worktree")
    op = data["op"]
    steps = ["wait boot complete","sleep 0.8"]
    def send(line,delay=0.4):
        steps.extend([f"serial {line}\\n",f"sleep {delay}"])

    if op == "seed":
        if card.exists():
            raise ValueError("Session already exists")
        extras = ["load.mjs","emit.mjs","run.mjs"]
        modules = ["project_load.mjs","project_emit.mjs","project_run.mjs"]
        args = [a for src,dst in zip(modules,extras) for a in ("--extra",f"{source/src}={dst}")]
        subprocess.run([sys.executable,"examples/zclaw/image.py","-B",build,"--emu","--no-music",
                        "--no-firmware","-o",card,*args],check=True)
        send("czgit init",1)
        send("czgit checkout main radio",0.8)
    send("cd /wt/"+tree)
    if op in ("seed","view","edit"):
        data["id"]=uuid.uuid4().hex
        write(scratch/"request.json",data)
        subprocess.run(["mcopy","-o","-i",fat,scratch/"request.json","::request.json"],check=True)
        send("node /sd/load.mjs")
        steps.extend(["wait vfs-replied","sleep 0.3"])
        if op=="seed":
            # Import the fixture once. Only this private initial revision is automatic.
            for name in data["files"]:
                send("git add "+name)
            send("git commit -m seed",0.8)
            send("git status --short > /sd/seed.out")
            send("czgit fsck")
            steps.append("wait fsck: OK")
    elif op=="git":
        line=command(data["line"])
        send("wtstats reset")
        send("git "+line+" > /sd/git.out",0.7)
        send("echo $? > /sd/git.rc")
        send("wtstats")
    elif op=="stage":
        for name in data["stage"]:
            send("git add "+name)
        send("git status --short > /sd/status.out")
        send("czgit fsck")
        steps.append("wait fsck: OK")
    else:
        raise ValueError("Invalid operation")
    steps.append("sleep 0.4")
    proc=subprocess.run([sys.executable,"tools/emu/czrun.py","-k",build/"kernel8.img",
                         "--sd",card,"--timeout","30","--run","; ".join(steps)],
                        stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
    (job/"qemu.log").write_bytes(proc.stdout)
    proc.check_returncode()
    def read(name):
        return subprocess.check_output(["mtype","-i",fat,"::"+name]).decode()
    if op=="git":
        stats=re.findall(rb"payload_read=\d+ payload_write=\d+ blob_queries=\d+ buffers=\d+",proc.stdout)
        return dict(exit=int(read("git.rc")),output=read("git.out").rstrip("\r\n"),
                    stats=stats[-1].decode() if stats else None)
    if op=="stage":
        status=read("status.out").splitlines()
        if sorted(status)!=sorted("M  "+p for p in data["stage"]):
            raise ValueError("Unexpected index: "+repr(status))
        return dict(staged=data["stage"],status=status)
    reply=json.loads(read("reply.json"))
    if reply.pop("id")!=data["id"]:
        raise ValueError("Stale VFS response")
    if op=="seed" and read("seed.out").strip():
        raise ValueError("Seed import did not produce a clean worktree")
    return reply
