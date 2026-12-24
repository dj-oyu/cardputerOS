"""Windows + WSL local test. No API exposed on LAN, no access to real SD data."""
import argparse
from datetime import datetime
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
from urllib.request import Request, build_opener, ProxyHandler


def write(path, data):
    temp = path.with_suffix(".part")
    temp.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")
    temp.replace(path)


def guest(folder, build, jsx=False, edit=False):
    folder=folder.resolve()
    os.chdir(build.resolve().parents[1])
    # SLIRP maps 10.0.2.2 to WSL loopback. JSX can retry twice with diagnostics.
    done = threading.Event()
    requests = []

    class Bridge(BaseHTTPRequestHandler):
        def do_POST(self):
            if self.path != "/webhook?agent=sora" or len(requests)>=(3 if jsx else 1):
                return self.send_error(403)
            size = int(self.headers.get("Content-Length", "0"))
            if not 1 <= size <= (8192 if jsx or edit else 1024):
                return self.send_error(400)
            data = json.loads(self.rfile.read(size))
            if jsx and not data["message"].startswith("Build an editable JSX"):
                return self.send_error(400)
            if edit and not data["message"].startswith("Edit one exact substring"):
                return self.send_error(400)
            if not (jsx or edit) and data != {"message": "日本語であいさつして"}:
                print("Unexpected SKK input", repr(data), flush=True)
                return self.send_error(400)
            suffix = str(len(requests)) if jsx or edit else ""
            requests.append(suffix)
            done.clear()
            write(folder/f"request{suffix}.json", data)
            reply=folder/f"reply{suffix}.json"
            for _ in range(450 if jsx else 285):
                if reply.exists():
                    body = reply.read_bytes()
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                    done.set()
                    return
                time.sleep(.1)
            self.send_error(504)

    with HTTPServer(("127.0.0.1", 0), Bridge) as server, tempfile.TemporaryDirectory(dir=build) as tmp:
        t = Path(tmp)
        write(t/"config.json", {"agent": "sora", "url": f"http://10.0.2.2:{server.server_port}/webhook"})
        subprocess.run([sys.executable, "examples/zclaw/image.py", "-B", build, "--emu",
                        "--no-music", "--no-firmware", "--dictionary", build/"zcode.skk",
                        "--extra", f"{t}/config.json=zclaw/config.json", "--set", "net.ip=10.0.2.15",
                        "--set", "ssh.enabled=0", "--set", "net.ntp_auto=0",
                        "--set", "power.dim_s=0", "-o", t/"test.img"], check=True)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        steps = ["wait boot complete", "sleep 1.4", "key TAB", "sleep 1.5", "key j+ctrl",
                 "type Nihongo", "key SPACE", "sleep 0.5", "key ENTER", "type deaisatusite",
                 "sleep 0.4", "shot prompt.png", "key ENTER", "sleep 0.2", "key TAB",
                 "sleep 0.5", "shot waiting.png", "reply", "shot home.png", "key TAB",
                 "sleep 1.6", "shot chat.png", "key TAB", "sleep 0.5", r"serial app settings\n",
                 "sleep 0.6", "key h", "key ENTER", "sleep 0.3", "key END", "key ENTER",
                 "sleep 0.6", "shot api.png"]
        if jsx:
            steps = ["wait boot complete","sleep 1",r"serial czgit init\n","sleep 1",
                     r"serial czgit checkout main radio\n","sleep 1","key TAB","sleep 1.6",
                     "key TAB+shift","sleep 0.3","key TAB+shift","sleep 0.3",
                     "type /jsx radio Bounce animate a cyan ball bouncing up and down and add a size button",
                     "shot prompt.png","key ENTER","reply","shot generated.png","key o+ctrl",
                     "sleep 1.3","shot source.png","key F5","sleep 14","shot preview.png",
                     "sleep 0.45","shot motion.png","key ENTER","sleep 0.4","shot pressed.png"]
        if edit:
            steps=["wait boot complete","sleep 1",r"serial czgit init\n","sleep 1",
                   r"serial czgit checkout main radio\n","sleep 1","key TAB","sleep 1.5",
                   "key TAB+shift","sleep 0.3","key TAB+shift","sleep 0.3",
                   r"type /make radio lap --demo\n","sleep 2","key o+ctrl","sleep 1",
                   "key l+ctrl","sleep 1.5","key TAB+shift","sleep 0.3",r"type /edit Rename LAP COUNTER to SKY COUNTER\n",
                   "sleep 0.5","shot confirm.png","key ENTER","key y+ctrl","check-local","key n",
                   "sleep 0.5","check-local",r"type /edit Rename LAP COUNTER to SKY COUNTER\n",
                   "sleep 0.5","key y","reply",
                   "shot proposal.png","key y","sleep 1","shot saved.png",
                   "key o+ctrl","sleep 1","key F5","sleep 5","shot preview.png"]
        from types import SimpleNamespace
        sys.path.insert(0, str(Path("tools/emu").resolve()))
        import czrun
        opts=SimpleNamespace(kernel=str(build/"kernel8.img"), sd=str(t/"test.img"), audio=None,
            audio_fast=False, no_pv=False, battery=80, gdb=False, qemu="qemu-system-aarch64",
            qemu_arg=[], scale=2, net=True, net_link_up=True, ssh_port=0, helper=None,
            trace_net=False, quiet=False, hostfwd=[])
        emu=czrun.Emu(opts)
        try:
            emu.start()
            for step in steps:
                if step=="reply":
                    while True:
                        if not done.wait(46 if jsx else 29):
                            emu.screenshot(folder/"failure.png")
                            raise RuntimeError("No verified guest response")
                        time.sleep(1.5 if jsx else .8)
                        if done.is_set():
                            break
                elif step=="check-local":
                    assert not requests, "Unexpected upload before confirmation"
                elif step.startswith("shot "):
                    emu.screenshot(folder/step[5:])
                elif czrun.run_script(emu, step, 10):
                    raise RuntimeError(step)
        finally:
            emu.finish()
            server.shutdown()
        if jsx or edit:
            import sqlite3
            sys.path.insert(0,"tests/integration")
            from czgit_fixture import database
            db=sqlite3.connect(":memory:")
            db.deserialize(database(f"{t}/test.img@@1048576"))
            if edit:
                data,=db.execute("SELECT data FROM working JOIN blobs USING(hash) WHERE tree='radio' AND path='lap.js'").fetchone()
                (folder/"lap.js").write_bytes(data)
                message=json.loads((folder/"request0.json").read_text(encoding="utf8"))["message"]
                original=json.loads(message.split("\n",1)[1])["source"]
                assert "LAP COUNTER" in original and data.decode()==original.replace("LAP COUNTER","SKY COUNTER")
                assert not db.execute("SELECT 1 FROM staged").fetchone()
                return
            row=db.execute("SELECT data FROM working JOIN blobs USING(hash) WHERE tree='radio' AND path='Bounce.jsx'").fetchone()
            assert row and b"<Canvas" in row[0] and b"<Button" in row[0]
            (folder/"Bounce.jsx").write_bytes(row[0])
            from czlib import read_png
            def ball(name):
                _,_,rows=read_png(folder/(name+".png"))
                # Only measure the cyan sprite inside the preview canvas.
                points=[(x,y) for y in range(80,212) for x in range(60,556)
                        if rows[y][3*x]<40 and min(rows[y][3*x+1:3*x+3])>210]
                assert points, "Missing cyan ball"
                xs,ys=zip(*points)
                return (min(xs)+max(xs))/2,(min(ys)+max(ys))/2,len(points)
            a,b,c=map(ball,("preview","motion","pressed"))
            print("Ball x, y and area:",a,b,c)
            assert abs(a[0]-b[0])<=2 and abs(a[1]-b[1])>=2, "Expected vertical motion"
            assert abs(b[2]-c[2])>b[2]*.2, "Size button had no visible effect"


def host(args):
    root = Path.cwd()
    folder = root/"build/sora"/datetime.now().strftime("sync-%Y%m%d-%H%M%S")
    folder.mkdir(parents=True)
    print(folder, flush=True)
    home = Path(os.environ.get("SYNC_HOME", Path(os.environ["LOCALAPPDATA"])/"SyncStrata"))
    app = Path(args.sync).resolve().parents[1]
    config = json.loads((home/"run/cfg/auto.json").read_text(encoding="utf-8"))
    config.update(log=str(folder/"strata-auto.log"),port=args.port,slot_save_path=str(folder/"slots"))
    client = build_opener(ProxyHandler({}))
    server = app/"engine/serve/serve/server.py"
    address="127.0.0.1"
    if args.device_agent:
        import secrets
        config.update(host=address,api_key=secrets.token_hex(32))
    base = f"http://{address}:{args.port}"
    with (folder/"server.log").open("wb") as log, tempfile.TemporaryDirectory(dir=folder) as tmp:
        import socket
        with socket.socket() as probe:
            probe.bind((address,args.port))
        cfg=Path(tmp)/"local.json"
        write(cfg,config)
        # Own only this process tree. Never clean up other installations or sessions.
        child = subprocess.Popen([app/"python/python.exe","-s","-X","utf8",server,"--engine","strata",
                                 "--config",cfg,"--port",str(args.port),"--host",address],
                        cwd=server.parents[1], stdout=log,stderr=subprocess.STDOUT,
                        env=dict(os.environ,STRATA_KEEP_LEFTOVERS="1"),
                        creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            deadline=time.monotonic()+160
            while child.poll() is None and time.monotonic()<deadline:
                try:
                    with client.open(base+"/health",timeout=2) as r:
                        if r.status==200:
                            break
                except OSError:
                    time.sleep(1)
            else:
                raise RuntimeError("Engine startup failed or timed out")
            base+="/v1"
            headers={"x-api-key":config["api_key"]} if args.device_agent else {}
            with client.open(Request(base+"/models",headers=headers),timeout=5) as resp:
                model = json.load(resp)["data"][0]["id"]
            print("Engine ready",model,flush=True)
            if args.device_agent:
                subprocess.run(["wsl","-e","timeout","-k","5","420","python3","-u",
                                "examples/zclaw/device_test.py","-B",args.build,
                                "--folder",folder.relative_to(root).as_posix(),
                                "--port",str(args.port),"--model",model],
                                input=config["api_key"].encode(),timeout=440,check=True)
                return
            if args.jsx or args.edit:
                mode="edit" if args.edit else "jsx"
                with (folder/"qemu.log").open("wb") as output:
                    proc = subprocess.Popen(["wsl","-e","timeout","-k","3","108","python3","-u",
                        "examples/zclaw/sync_strata_test.py","--"+mode,"--guest",folder.relative_to(root).as_posix(),
                        "-B",args.build],stdout=output,stderr=subprocess.STDOUT)
                    try:
                        for index in range(1 if args.edit else 3):
                            path=folder/f"request{index}.json"
                            while proc.poll() is None and not path.exists():
                                time.sleep(.2)
                            if not path.exists():
                                break
                            prompt=json.loads(path.read_text(encoding="utf-8"))["message"]
                            data=dict(model=model,messages=[{"role":"user","content":prompt}],
                                      max_tokens=1024,temperature=0,chat_template_kwargs={"enable_thinking":False})
                            req=Request(base+"/chat/completions",json.dumps(data).encode(),{"Content-Type":"application/json"})
                            with client.open(req,timeout=41) as r:
                                result=json.load(r)
                            answer=result["choices"][0]["message"]["content"].strip()
                            print(mode,"attempt",index+1,len(answer),flush=True)
                            write(folder/f"reply{index}.json",dict(response=answer,model=model,usage=result.get("usage")))
                    finally:
                        code=proc.wait(timeout=115)
                    if code:
                        raise RuntimeError(f"{mode} test failed ({code})")
                return
            if args.tools or args.repair or args.project or args.git:
                from openrouter_test import agent
                def infer(messages,tools):
                    data = dict(model=model,messages=messages,tools=tools,temperature=0,
                                max_tokens=1536 if args.project and any(args.project.glob("*.tsx")) else 512,
                                chat_template_kwargs={"enable_thinking":False})
                    req = Request(base+"/chat/completions",json.dumps(data).encode(),{"Content-Type":"application/json"})
                    if time.monotonic()>deadline:
                        raise TimeoutError("Local tool test deadline")
                    start=time.monotonic()
                    with client.open(req,timeout=45) as r:
                        result=json.load(r)
                    msg=result["choices"][0]["message"]
                    return dict(model=model,usage=result.get("usage"),elapsed_s=round(time.monotonic()-start,3),
                                message={k:msg[k] for k in ("role","content","tool_calls") if k in msg})
                deadline=time.monotonic()+(420 if args.project else 240)
                agent(folder.relative_to(root),args.build,False,Path(tmp).relative_to(root),infer,
                      repair=args.repair,root=args.project,task=args.task,git=args.git)
                if args.review and args.project:
                    import shutil
                    shutil.copyfile(Path(tmp)/"project.img",folder/"review.img")
                    subprocess.run(["wsl","-e","timeout","15","python3","examples/zclaw/history_review.py",
                                    "-B",args.build,str(folder.relative_to(root).as_posix()),"--install"],
                                   check=True,timeout=25)
                return
            with (folder/"qemu.log").open("wb") as output:
                proc = subprocess.Popen(["wsl","-e","timeout","-k","3","55","python3","-u",
                                         "examples/zclaw/sync_strata_test.py","--guest",str(folder.relative_to(root)).replace("\\","/"),
                                         "-B",args.build],stdout=output,stderr=subprocess.STDOUT)
                try:
                    for _ in range(240):
                        if (folder/"request.json").exists() or proc.poll() is not None:
                            break
                        time.sleep(.1)
                    prompt = json.loads((folder/"request.json").read_text(encoding="utf-8"))["message"]
                    data = {"model": model, "messages": [
                        {"role": "system", "content": "あなたはソラ。日本語で短く一言、16文字以内で答えてください。"},
                        {"role": "user", "content": prompt}],
                        "max_tokens": 96, "temperature": 0, "chat_template_kwargs": {"enable_thinking": False}}
                    start = time.monotonic()
                    req = Request(base+"/chat/completions",json.dumps(data).encode(),{"Content-Type":"application/json"})
                    with client.open(req,timeout=26) as r:
                        result = json.load(r)
                    answer = result["choices"][0]["message"]["content"].strip()
                    if not answer:
                        raise RuntimeError("Empty model output")
                    write(folder/"reply.json",{"response":answer,"provider":"Sync-Strata","model":model})
                    write(folder/"inference.json",{"model":model,"elapsed_s":round(time.monotonic()-start,3),
                          "usage":result.get("usage"),"answer":answer})
                    print(answer,flush=True)
                finally:
                    code = proc.wait(timeout=62)
                if code:
                    raise RuntimeError(f"QEMU test failed ({code})")
        finally:
            if child.poll() is None:
                child.terminate()
                child.wait(timeout=15)
            print("Local server stopped",flush=True)


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--sync",default="sync.cmd")
    p.add_argument("--review",action="store_true",help="Keep the private project SD for history review")
    mode=p.add_mutually_exclusive_group()
    mode.add_argument("--device-agent",action="store_true")
    mode.add_argument("--tools",action="store_true")
    mode.add_argument("--git",action="store_true")
    mode.add_argument("--repair",action="store_true")
    mode.add_argument("--jsx",action="store_true")
    mode.add_argument("--edit",action="store_true")
    mode.add_argument("--project",type=Path)
    p.add_argument("--task")
    p.add_argument("--port",type=int,default=18181)
    p.add_argument("--guest",type=Path)
    p.add_argument("-B","--build",required=True)
    args=p.parse_args()
    if bool(args.project)!=bool(args.task):
        p.error("Use --project and --task together")
    if args.guest:
        guest(args.guest,Path(args.build).expanduser(),args.jsx,args.edit)
    else:
        host(args)
