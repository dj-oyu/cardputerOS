"""Measure actual HTTP parser CPU separately from TCP, then the SD handoff."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("-B",type=Path,required=True)
parser.add_argument("--low-memory", action="store_true")
args = parser.parse_args()
build = args.B
with tempfile.TemporaryDirectory(dir=build) as tmp:
    root = Path(tmp)
    scripts = root / "scripts"
    scripts.mkdir()
    (scripts / "iteration.mjs").write_bytes(Path(__file__).with_name("node_iteration_bench.mjs").read_bytes())
    (scripts / "parser.js").write_text(r"""
import {createServer} from "node:http";
import {Socket} from "node:net";
// Exercise the actual parser and socket flow control without opening TCP.
const server = createServer(req=>{
    req.on("data", b=>received+=b.length);
    req.on("end", ()=>complete++);
});
let received=0, complete=0;
server.on("clientError",e=>{throw e;});
function measure(name, header, payload, expected) {
    const input = Buffer.from("POST / HTTP/1.1\r\nHost: localhost\r\n"+header+"\r\n"+payload);
    const runs = [];
    received=complete=0;
    for (let n=0; n<6; n++) {
        const start=process.hrtime.bigint();
        for (let i=0;i<10;i++) {
            const socket = new Socket();
            server.emit("connection",socket);
            socket.emit("data",input);
            socket.emit("close");
        }
        if (n) runs.push(Number(process.hrtime.bigint()-start)/10000);
    }
    if (complete!==60 || received!==60*expected) throw Error(name+" counts");
    console.log("parse-us",name,runs.sort((a,b)=>a-b)[2]);
}
measure("normal","Content-Length: 1024\r\n","x".repeat(1024),1024);
measure("long","X-Field: "+"a".repeat(4096)+"\r\nContent-Length: 1\r\n","x",1);
measure("chunks","Transfer-Encoding: chunked\r\n","8\r\n12345678\r\n".repeat(128)+"0\r\n\r\n",1024);
console.log("parser-ok");
""")
    (scripts / "json.js").write_text("""
const mode = process.argv[2];
const bytes = new Uint8Array(256 * 1024).fill(97);
bytes[0] = bytes[bytes.length - 1] = 34;
const times = [];
const plain = "a".repeat(bytes.length-2);
const input = mode === "mixed" ? "aa日😀".repeat(16384) : mode === "records" ?
    Array.from({length:256}, (_,i)=>({id:i,key:"abc",flag:true})) : plain;
const serialize = !["direct","text"].includes(mode);
const expected = serialize ? JSON.stringify(input) : plain;
for (let i=0; i<6; ++i) {
    const response = serialize ? null : new Response(bytes);
    const start = process.hrtime.bigint();
    const result = serialize ? JSON.stringify(input) :
        mode === "direct" ? await response.json() : JSON.parse(await response.text());
    if (i) times.push(Number(process.hrtime.bigint()-start)/1000);
    if (result !== expected) throw Error("JSON");
}
console.log("json-us",mode,times.sort((a,b)=>a-b)[2]);
""")
    (scripts / "file.js").write_text("""
import fs from "node:fs/promises";
const p="/sd/bench.dat";
const b = await fs.readFile(p);
if (b.length!==1048576 || b[0]!==97 || b[b.length-1]!==98) throw Error("read");
b[0]=100;
const size = b.length;
const moved = b.buffer.transfer(size+8);
if (b.length!==0 || new Uint8Array(moved)[0]!==100 || new Uint8Array(moved)[size]!==0) throw Error("transfer");
console.log("read-ok");
""")
    (scripts / "save.js").write_text("""
import fs from "node:fs/promises";
const chunk = Buffer.alloc(4096, 65);
let left=256;
const reader={read:async()=>left-- ? {value:chunk} : {done:true},releaseLock(){},async cancel(){}};
const start=process.hrtime.bigint();
await fs.writeFile("/sd/saved.dat",{getReader:()=>reader});
if ((await fs.stat("/sd/saved.dat")).size!==1048576) throw Error("size");
console.log("save-ms",Number(process.hrtime.bigint()-start)/1e6);
""")
    (root / "data").write_bytes(b"ab"*524288)
    card = root / "bench.img"
    subprocess.run([sys.executable,"tools/mkimage.py","--emu","--no-music","--no-firmware",
                    "-B",build,"-o",card,"--extra","lib/node/sd=tools/node",
                    "--extra",f"{scripts}=scripts","--extra",f"{root / 'data'}=bench.dat"],check=True)
    limit = "--memory-limit-mib=2 " if args.low_memory else ""
    steps = [r"wait boot complete; sleep 1; serial node /sd/scripts/parser.js\n; wait parser-ok",
             r"sleep 0.5; serial node /sd/scripts/iteration.mjs\n; waitnew iteration-ok",
             r"sleep 0.5; serial node /sd/scripts/json.js text\n; wait json-us text",
             r"sleep 0.5; serial node /sd/scripts/json.js direct\n; wait json-us direct",
             r"sleep 0.5; serial node /sd/scripts/json.js ascii\n; wait json-us ascii",
             r"sleep 0.5; serial node /sd/scripts/json.js mixed\n; wait json-us mixed",
             r"sleep 0.5; serial node /sd/scripts/json.js records\n; wait json-us records",
             r"sleep 0.5; serial node /sd/scripts/save.js\n; wait save-ms",
             f"sleep 0.5; serial node {limit}/sd/scripts/file.js\\n; wait read-ok; sleep 0.4"]
    subprocess.run([sys.executable,"tools/emu/czrun.py","-k",build / "kernel8.img","--sd",card,
                    "--timeout","70","--run","; ".join(steps)],check=True)
