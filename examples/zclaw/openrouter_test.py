"""Windows host driver. The guest and all logs stay credential-free."""
from pathlib import Path
import argparse
from datetime import datetime
import subprocess
import sys
import tempfile
import json
import re
import time
from urllib.request import build_opener, HTTPRedirectHandler, ProxyHandler, Request
from urllib.error import HTTPError

MODEL = "z-ai/glm-5.3:free"
API = "https://openrouter.ai/api/v1/chat/completions"


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


def key():
    source = Path(__file__).resolve().parents[3] / ".env"
    for line in source.read_text(encoding="utf-8-sig").splitlines():
        m = re.fullmatch(r"""\s*(?:export\s+)?OPENROUTER_API_KEY\s*=\s*["']?([a-zA-Z0-9_.-]+)["']?\s*(?:#.*)?""", line)
        if m:
            return m[1]
    raise RuntimeError("Missing OPENROUTER_API_KEY")


def complete(messages, tools=None, timeout=40):
    payload = dict(model=MODEL, messages=messages, max_tokens=1536, temperature=0,
                   reasoning={"effort":"low"}, provider={"allow_fallbacks":True})
    if tools:
        payload.update(tools=tools, tool_choice="auto")
    client=build_opener(ProxyHandler({}),NoRedirect())
    req=Request(API, json.dumps(payload).encode(), {"Content-Type":"application/json",
                "Authorization":"Bearer "+key()})
    start=time.monotonic()
    try:
        with client.open(req,timeout=timeout) as r:
            data=json.load(r)
    except HTTPError as exc:
        try:
            err=json.loads(exc.read())["error"]
            reason=err["message"]+" "+str((err.get("metadata") or {}).get("raw",""))
        except (KeyError, ValueError, TypeError):
            reason="HTTP error"
        data={"error":{"code":exc.code,"message":str(reason).replace(key(),"[removed]")[:180]}}
        if exc.headers.get("Retry-After"):
            data["retry_after"]=exc.headers["Retry-After"]
    elapsed=round(time.monotonic()-start,3)
    if "error" in data:
        return {"error":data["error"].get("code",502),"reason":data["error"].get("message"),"retry_after":data.get("retry_after"),"elapsed_s":elapsed}
    msg=data["choices"][0]["message"]
    return dict(elapsed_s=elapsed,model=data.get("model"),usage=data.get("usage"),
                message={k:msg[k] for k in ("role","content","tool_calls") if k in msg})


from sync_strata_test import write


def chat(folder, build):
    with (folder/"qemu.log").open("wb") as log:
        proc = subprocess.Popen(["wsl","-e","timeout","-k","3","55","python3","-u",
                                "examples/zclaw/sync_strata_test.py","--guest",folder.as_posix(),
                                "-B",build],stdout=log,stderr=subprocess.STDOUT)
        try:
            for _ in range(240):
                if (folder/"request.json").exists() or proc.poll() is not None:
                    break
                time.sleep(.1)
            prompt=json.loads((folder/"request.json").read_text(encoding="utf-8"))
            if prompt!={"message":"日本語であいさつして"}:
                raise RuntimeError("Unexpected guest input")
            result=complete([{"role":"system","content":"あなたはソラ。日本語で16文字以内の一言で答えて。"},
                             {"role":"user","content":prompt["message"]}],timeout=25)
            write(folder/"inference.json",result)
            reply=result.get("message",{}).get("content")
            write(folder/"reply.json",{"provider":"OpenRouter","model":MODEL,
                  "response":reply,"error":result.get("error") or (None if reply else 502)})
            print(result.get("error") or reply,flush=True)
        finally:
            code=proc.wait(timeout=60)
        if code or not reply:
            raise RuntimeError("Chat incomplete. See "+str(folder))


STEPS = ["czgit_status", "create_hono", "test_hono", "czgit_add", "czgit_status"]


def device(folder, build, step, scratch):
    import os
    import sqlite3
    folder = folder.resolve()
    card = scratch.resolve() / 'test.img'
    os.chdir(build.resolve().parents[1])
    sys.path.insert(0, "tests/integration")
    from czgit_fixture import database
    fat = f"{card}@@1048576"
    if step == 0:
        subprocess.run([sys.executable, "examples/zclaw/image.py", "-B", build,
                        "--emu", "--no-music", "--no-firmware", "-o", card], check=True)
    if step == 1:
        subprocess.run(["mcopy", "-i", fat, folder/"route.json", "::zclaw/hono.json"], check=True)
    commands = [
        ["czgit init", "czgit checkout main radio", "cd /wt/radio", "czgit status --short"],
        ["node /sd/zclaw/make.mjs radio hello --hono --demo"],
        ["node /wt/radio/hello.js --test"],
        ["cd /wt/radio", "czgit add hello.js"],
        ["cd /wt/radio", "czgit status --short", "czgit fsck"],
    ][step]
    steps = ["wait boot complete", "sleep 1"]
    for command in commands:
        steps += [f"serial {command}\\n", "sleep 0.8"]
    marker = ["/wt/radio main", "Created /wt/radio/hello.js", "hono-ok 200", "", "fsck: OK"][step]
    if marker:
        steps += ["wait "+marker, "sleep 0.4"]
    result = subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build/"kernel8.img",
                             "--sd", card, "--timeout", "17", "--run", "; ".join(steps)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (folder/f"{step}.log").write_bytes(result.stdout)
    result.check_returncode()
    db = sqlite3.connect(":memory:")
    db.deserialize(database(fat))
    working = db.execute("SELECT path,data FROM working JOIN blobs USING(hash) WHERE tree='radio'").fetchall()
    staged = db.execute("SELECT path,data FROM staged JOIN blobs USING(hash)").fetchall()
    if step == 4:
        state = "A  hello.js" if staged else "?? hello.js" if working else "clean"
        if state != "clean" and state.encode() not in result.stdout:
            raise RuntimeError("Status disagrees with database")
        write(folder/"status.json",{"status":state})
        return
    if [p for p,_ in working] != (["hello.js"] if step else []) or (step==3 and staged!=working) or (step<2 and staged):
        raise RuntimeError("Unexpected working tree or index")
    if step == 2:
        body = re.search(rb'hono-ok 200 (\{[^\r\n]+\})',result.stdout)
        write(folder/"http.json",{"status":200,"body":json.loads(body[1])})
    if step == 1:
        (folder/"hello.js").write_bytes(working[0][1])
    if step >= 2 and working[0][1] != (folder/"hello.js").read_bytes():
        raise RuntimeError("Tested source changed")


def agent(folder, build, fixture, scratch, infer=complete, repair=False, root=None, task=None):
    from dev_mcp import Worktree, TOOLS, SYSTEM, TASK, tool
    tree = None
    if repair or root:
        import project
        tree=project.Project(folder,build,scratch,root or Path(__file__).with_name("repair"))
        TOOLS=project.tools(tool)
        TASK=task or project.TASK
    face = json.loads(subprocess.check_output(["node","--input-type=module","-e",
        "import {tool} from './examples/zclaw/avatar/shared/expression.js';console.log(JSON.stringify(tool))"]))
    tools = [{"type":"function","function":dict(name=t["name"],description=t["description"],
              parameters=t["inputSchema"])} for t in [*TOOLS,face]]
    messages = [{"role":"system","content":SYSTEM+" 報告の前にset_expressionで結果に合う表情を選んで。"},
                {"role":"user","content":TASK}]
    expression = None
    refused = False
    scripted = iter([("czgit_status",{}),("create_hono",{"path":"/hello/:name","greeting":"こんにちは"}),
                     ("czgit_add",{}),("test_hono",{}),("czgit_add",{}),("czgit_status",{}),
                     ("set_expression",{"key":"happy"})])
    for turn in range(18 if repair or root else 12):
        if fixture:
            entry = next(scripted,None)
            if not entry:
                assert tree.checked and expression and refused
                return
            calls = [dict(id=str(turn),function=dict(name=entry[0],arguments=json.dumps(entry[1])))]
            msg = dict(role="assistant",tool_calls=calls)
        else:
            result = infer(messages,tools)
            write(folder/f"model-{turn}.json",result)
            if "error" in result:
                raise RuntimeError(str(result))
            msg = result["message"]
            calls = msg.get("tool_calls")
            if not calls:
                if not msg.get("content") or (not root and not (tree and tree.checked)):
                    raise RuntimeError("Incomplete development task")
                write(folder/"summary.json",dict(response=msg["content"],expression=expression))
                print(msg["content"],flush=True)
                return
        messages.append(msg)
        for index, call in enumerate(calls):
            name = call["function"]["name"]
            raw = call["function"]["arguments"]
            try:
                args = json.loads(raw) if isinstance(raw,str) else raw
                if name == "set_expression":
                    if not isinstance(args,dict) or args.get("key") not in face["inputSchema"]["properties"]["key"]["enum"] or set(args)-{"key","seconds"}:
                        raise ValueError("Invalid expression")
                    seconds=args.get("seconds",5)
                    if type(seconds) not in (int,float) or not .25<=seconds<=60:
                        raise ValueError("seconds must be 0.25 to 60")
                    expression=args
                    outcome="次の返信に設定: "+args["key"]
                else:
                    if tree is None:
                        tree=Worktree(folder,build,scratch)
                    outcome=tree.call(name,args)
            except ValueError as exc:
                outcome="Error: "+str(exc)
                if fixture:
                    assert name=="czgit_add" and not tree.staged
                    refused=True
            print(name,outcome[:120],flush=True)
            write(folder/f"tool-{turn}-{index}.json",dict(name=name,outcome=outcome))
            messages.append(dict(role="tool",tool_call_id=call["id"],content=outcome))
    raise RuntimeError("Tool call budget exhausted")


def run(mode,build):
    folder=Path("build/sora")/datetime.now().strftime("openrouter-"+mode+"-%Y%m%d-%H%M%S")
    folder.mkdir(parents=True)
    print(folder,flush=True)
    if mode=="chat":
        chat(folder,build)
    else:
        with tempfile.TemporaryDirectory(dir=folder) as scratch:
            agent(folder,build,mode=="fixture",folder/Path(scratch).name)


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("-B",required=True)
    parser.add_argument("mode",choices=["chat","tools","fixture","device"])
    parser.add_argument("--folder", type=Path)
    parser.add_argument("--scratch", type=Path)
    parser.add_argument("--step", type=int, choices=range(len(STEPS)))
    args=parser.parse_args()
    if args.mode == "device":
        device(args.folder, Path(args.B), args.step, args.scratch)
    else:
        run(args.mode,args.B)
