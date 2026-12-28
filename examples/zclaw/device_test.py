"""Boot a clean device, type a request. No host tool dispatch or database import."""
import argparse
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import socketserver
import threading

# SLIRP's 10.0.2.2 reaches WSL localhost, not Windows localhost. This test
# transport copies opaque bytes only, with no HTTP parsing or message files.
WIN_TCP = """
import os,socket,sys,threading
s=socket.create_connection(('127.0.0.1',int(sys.argv[1])),timeout=80)
def send():
    while data:=os.read(0,65536):
        s.sendall(data)
    s.shutdown(socket.SHUT_WR)
threading.Thread(target=send,daemon=True).start()
while data:=s.recv(65536):
    sys.stdout.buffer.write(data)
"""

class Link(socketserver.BaseRequestHandler):
    def handle(self):
        with subprocess.Popen(["python.exe","-u","-c",WIN_TCP,str(a.port)],
                              stdin=subprocess.PIPE,stdout=subprocess.PIPE,bufsize=0) as proc:
            def write():
                try:
                    while data:=self.request.recv(65536):
                        proc.stdin.write(data)
                finally:
                    proc.stdin.close()
            threading.Thread(target=write,daemon=True).start()
            try:
                while data:=proc.stdout.read(65536):
                    self.request.sendall(data)
            finally:
                if proc.poll() is None:
                    proc.terminate()

p=argparse.ArgumentParser()
p.add_argument("-B",type=Path,required=True)
p.add_argument("--folder",type=Path,required=True)
p.add_argument("--port",type=int,required=True)
p.add_argument("--model",required=True)
a=p.parse_args()
folder=a.folder.resolve()
src=Path(__file__).resolve().parent
os.chdir(a.B.parents[1])
with socketserver.ThreadingTCPServer(("127.0.0.1",0),Link) as net, tempfile.TemporaryDirectory(dir=a.B) as tmp:
    net.daemon_threads=True
    threading.Thread(target=net.serve_forever,daemon=True).start()
    url=f"http://10.0.2.2:{net.server_address[1]}/v1/chat/completions"
    t=Path(tmp)
    card=t/"test.img"
    key=sys.stdin.read().strip()
    assert len(key)==64
    (t/"inference.json").write_text(json.dumps(dict(url=url,model=a.model,key=key,privateTest=True)))
    (t/"seed.mjs").write_text("""
import {readFileSync,writeFileSync} from "node:fs";
for(const name of ["App.tsx","logic.ts","Meter.tsx","check.json","expected.json","task.txt"])
    writeFileSync("/wt/radio/"+name,readFileSync("/sd/focus/"+name));
console.log("fixture ready");
""")
    subprocess.run([sys.executable,src/"image.py","-B",a.B,"--emu","--no-music","--no-firmware",
        "--dictionary",a.B/"zcode.skk","--extra",f"{src}/focus=focus","--extra",f"{src}/focus-task.txt=focus/task.txt",
        "--extra",f"{t}/seed.mjs=seed.mjs","--extra",f"{t}/inference.json=zclaw/inference.json",
        "--set","net.ip=10.0.2.15","--set","net.gateway=10.0.2.2","--set","ssh.enabled=0","--set","net.ntp_auto=0",
        "--set","power.dim_s=0","--set","power.sleep_s=0","-o",card],check=True)
    steps=["wait boot complete","sleep 1"]
    for cmd in ["czgit init","czgit checkout main radio","node /sd/seed.mjs","cd /wt/radio",
                "git add App.tsx","git add logic.ts","git add Meter.tsx","git add check.json",
                "git add expected.json","git add task.txt","git commit -m seed","git status --short"]:
        steps.extend(["serial "+cmd+r"\n","sleep 0.85"])
        if cmd.startswith("node "):steps.extend(["wait fixture ready","sleep 0.6"])
    steps+=["key TAB","wait UI mounted","sleep 0.8",
        "key w+ctrl","sleep 0.3",r"type radio\n","sleep 0.3",f"shot {t}/readonly.png",
        "key TAB+shift","sleep 0.3",f"shot {t}/ask.png","key TAB+shift","sleep 0.3",
        f"shot {t}/automatic.png",r"type @task\n",
        "sleep 1",f"shot {t}/start.png",
        "wait zclaw agent DONE","sleep 1",f"shot {t}/reply.png","sleep 0.3"]
    with (folder/"qemu.log").open("wb") as log:
        run=subprocess.run([sys.executable,"-u","tools/emu/czrun.py","-k",a.B/"kernel8.img",
            "--sd",card,"--net","--net-link-up","--ssh-port","0","--timeout","350",
            "--run","; ".join(steps)],stdout=log,stderr=subprocess.STDOUT)
    for f in t.glob("*.png"):
        (folder/f.name).write_bytes(f.read_bytes())
    subprocess.run(["cp","--sparse=always",card,folder/"review.img"],check=True)
    run.check_returncode()
    db=folder/"history.db"
    db.write_bytes(subprocess.check_output(["mtype","-i",f"{card}@@1048576","::zclaw/history.db"]))
    with sqlite3.connect(db) as conn:
        print(conn.execute("select title,status,model,tokens from tasks").fetchall())
        print(conn.execute("select kind,label from events order by id").fetchall())
        assert conn.execute("select status from tasks").fetchone()==(1,)
