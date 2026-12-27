"""Exercise the real on-device tools with deterministic inference responses."""
import argparse
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B", type=Path, required=True)
mode=parser.add_mutually_exclusive_group()
mode.add_argument("--stall",action="store_true")
mode.add_argument("--preview",action="store_true")
args = parser.parse_args()
build = args.B
server = r"""
import {openSync,closeSync,writeFileSync} from "node:fs";
import {createServer} from "node:http";
const edit=(path,replace,find="")=>["edit_file",{path,find,replace}];
const first="test('one',()=>{console.log('x'.repeat(2300));assert.equal(value,1)});";
const second="test('two',()=>{assert.equal(value+1,2)});";
const app="export default function App(){return <Column><Text>42</Text></Column>}";
const sketch="void draw(float t){glBegin(GL_TRIANGLES);glColor3f(1,0,0);glVertex2f(-1,-1);glVertex2f(1,-1);glVertex2f(0,1);glEnd();}";
const steps=[
    [edit("ring.c",sketch)],
    [["edit_file",{path:"ring.c",replace:"vec3 partial;"}]],
    [edit("ring.c","} else {")],
    [["read_file",{path:"ring.c"}]],
    [edit("value.ts","export const value=2;"),edit("value.test.ts","import test from 'node:test';import assert from 'node:assert/strict';import {value} from './value.js';"+first+second)],
    [edit("value.ts","value=1","value=2"),["node_test",{}]],
    [edit("value.test.ts","",second)],
    [edit("App.tsx",app)],
    [["git",{command:"status --short"}]],
    [edit("value.ts","value=3","value=1")],
];
const stall=STALL,preview=PREVIEW;
if(preview)steps.length=1;
if(stall){
    steps.length=0;
    steps.push([edit("v.js","export const v=1;"),edit("v.test.js","import test from 'node:test';import assert from 'node:assert/strict';import {v} from './v.js';test('value',()=>assert.equal(v,1))")]);
    steps.push([edit("v.js","v=2; //0","v=1;")]);
    for(let i=1;i<=4;i++)steps.push([edit("v.js","//"+i,"//"+(i-1))]);
}
let n=0;
const server=createServer((req,res)=>{
    let data="";
    req.on("data",chunk=>data+=chunk);
    req.on("end",()=>{
        const {messages,tools:available}=JSON.parse(data);
        if(stall&&n===6)console.log("halted",!available,messages.at(-1).content);
        const tools=messages.filter(m=>m.role==="tool");
        if(n)console.log("facts",n,tools.slice(-steps[n-1].length).map(m=>m.content.split("\n").filter(l=>l.includes("[Observation]")).join("|")).join("|"));
        const calls=steps[n++];
        const message=calls?{content:"",tool_calls:calls.map(([name,args],i)=>({type:"function",id:"id"+n+"x"+i,function:{name,arguments:JSON.stringify({say:"確認",...args})}}))}:{content:preview?"失敗を確認しました。長い返信を一行ずつ上下にスクロールして読めます。":"失敗を確認、未解決。"};
        function send(){
            res.end(JSON.stringify({choices:[{message}],usage:stall?{prompt_tokens:n===3?17:7,completion_tokens:3}:{total_tokens:10}}));
            if(!calls)server.close();
        }
        if(preview&&!calls){
            const photo=messages.find(m=>Array.isArray(m.content)&&m.content[1]?.image_url?.url?.startsWith("data:image/png;base64,"));
            if(photo)writeFileSync("/sd/received.png",Buffer.from(photo.content[1].image_url.url.split(",")[1],"base64"));
            console.log("attachment",!!photo);
            setTimeout(send,34000);
        }else if(stall&&n===2)setTimeout(()=>{
            const fd=openSync("/sd/zclaw/history.db","r");
            console.log("history reader opened");
            send();
            setTimeout(()=>{closeSync(fd);console.log("history reader closed")},1200);
        },4500);
        else send();
    });
});
server.listen(42617,"127.0.0.1",()=>console.log("ready-mock"));
"""
with tempfile.TemporaryDirectory(dir=build) as temp:
    t = Path(temp)
    card = t / "test.img"
    (t / "server.mjs").write_text(server.replace("STALL",str(args.stall).lower()).replace("PREVIEW",str(args.preview).lower()), encoding="utf8")
    (t / "cfg").write_text('{"url":"http://127.0.0.1:42617/v1/chat/completions","model":"mock","name":"Local","images":true}')
    subprocess.run([sys.executable, "examples/zclaw/image.py", "-B", build, "--emu", "--no-precompile",
                    "--no-music", "--no-firmware", "--set", "power.sleep_s=0", "--set", "home.split=1", "--set", "zclaw.online=1",
                    "--extra", f"{t}/server.mjs=server.mjs", "--extra", f"{t}/cfg=zclaw/inference.json",
                    "-o", card], check=True)
    script = r"wait boot complete; sleep 1; serial czgit init\n; waitnew commit main; serial czgit checkout main lab\n; waitnew /wt/lab main; sleep 1; serial node /sd/server.mjs &\n; waitnew ready-mock; serial zclaw --ask lab checks\n; waitnew request finished in; sleep 2"
    if args.stall:
        script=script.replace("waitnew request finished in",f"wait kind=5 node --test tokens=10; sleep 0.8; shot {build}/lamp-green.png; waitnew request finished in; sleep 1; shot {build}/lamp-red.png; key TAB; sleep 3; shot {build}/lamp-home.png")
    if args.preview:
        script=script.replace("waitnew request finished in",f"wait image preview opened; wait first avatar frame; sleep 1; shot {build}/attachment.png; wait image preview closed; key ESC; sleep 1; shot {build}/after-close.png; waitnew request finished in; sleep 0.4; shot {build}/after-reply.png; key DOWN; sleep 0.4; shot {build}/reply-down.png; key LEFT; sleep 0.3; shot {build}/reply-left.png; key UP; sleep 0.4; shot {build}/reply-up.png")
    log = build / "zclaw-observation.log"
    with log.open("wb") as out:
        subprocess.run([sys.executable, "tools/emu/czrun.py", "-k", build / "kernel8.img",
                        "--sd", card, "--timeout", "235", "--run", script],
                       stdout=out, stderr=subprocess.STDOUT, check=True)
    db = sqlite3.connect(":memory:")
    db.deserialize(subprocess.check_output(["mtype", "-i", f"{card}@@1048576", "::/zclaw/history.db"]))
    rows = list(db.execute("select kind,label,body from events order by id"))
    for kind,label,text in rows:
        if kind in (4,5):
            print(label, text[:160])
    if args.preview:
        serial=log.read_text(errors="replace")
        assert "attachment true" in serial and "image preview closed" in serial
        assert rows[-1][0]==1 and "失敗を確認" in rows[-1][2],rows[-1]
        def image_bytes(path):
            return subprocess.check_output(["mtype","-i",f"{card}@@1048576","::/"+path])
        received=image_bytes("received.png")
        assert received==image_bytes("zclaw/sketch.png")
        (build/"attachment-original.png").write_bytes(received)
        from czlib import read_png
        def bubble(name):
            w,h,rows=read_png(build/(name+".png"))
            scale=w//320
            return [row[20*3*scale:116*3*scale] for row in rows[41*scale:89*scale]]
        before,down,left,up=map(bubble,["after-reply","reply-down","reply-left","reply-up"])
        line=len(before)//3
        assert before!=down and down[:-line]==before[line:]
        assert left==down and up==before
        print("PASS preview")
        sys.exit(0)
    if args.stall:
        assert db.execute("select input_tokens,output_tokens from task_usage order by task desc limit 1").fetchone()==(59,21)
        assert db.execute("select tokens from tasks order by id desc limit 1").fetchone()==(80,)
        assert any(label=="期待値を再確認" and "2回" in text and "20 tok" in text for _,label,text in rows)
        checks = [text for _,label,text in rows if label=="node --test"]
        assert len(checks)==6 and "GREEN" in checks[0] and all("RED" in t for t in checks[1:]),checks
        assert all('"actual":2,"expected":1' in t for t in checks[1:])
        assert [label for _,label,_ in rows if label in ("期待値を再確認","検証停滞・編集停止")]==["期待値を再確認","検証停滞・編集停止"]
        serial = log.read_text(errors="replace")
        assert "halted true" in serial and "history reader closed" in serial
        print("PASS stall")
        sys.exit(0)
    assert sum(kind==3 and text=="ring.c 更新" for kind,_,text in rows)==1
    assert any(label=="read_file" and "glBegin" in text for _,label,text in rows)
    checks = [text for _,label,text in rows if label=="node --test"]
    assert len(checks)==5 and "RED" in checks[0] and "GREEN" in checks[1]
    assert "test count decreased 2 -> 1" in checks[2]
    assert any("GUI"==label and "SMOKE" in text for _,label,text in rows)
    assert any(label=="TinyGL" and "PASS" in text for _,label,text in rows)
    ts = [text for _,label,text in rows if label=="TypeScript"]
    assert len(ts)==5 and all("PASS" in text for text in ts), ts
    serial = log.read_text(errors="replace")
    assert "facts 10 [Observation] TypeScript r7 PASS|[Observation] node --test r7 RED (implementation edited)|[Observation] GUI r7 SMOKE" in serial
    assert "RED" in checks[-1] and any(label=="検証の注意点" for _,label,_ in rows)
    assert "未解決" in rows[-1][2]
    print("PASS observation")
