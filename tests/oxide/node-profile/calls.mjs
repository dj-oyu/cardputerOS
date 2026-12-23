import net from "node:net";
import http from "node:http";
import {readFile,writeFile,unlink} from "node:fs/promises";
import {PassThrough} from "node:stream";
import {join} from "node:path";
const url="http://127.0.0.1:8123/ping", path="/tmp/qemu-profile.bin";
const data=Buffer.alloc(4096,42);
async function bench(name,fn) {
    for(let i=0;i<4;i++) await fn();
    if (!globalThis.__profile) {
        const times=[];
        for(let i=0;i<48;i++){
            const t=performance.now();
            await fn();
            times.push(Math.round((performance.now()-t)*1000));
        }
        times.sort((a,b)=>a-b);
        console.log("TIME",name,(times[23]+times[24])/2,times[45]);
        return;
    }
    __profile(-1);
    for(let i=0;i<16;i++) await fn();
    const rows=[];
    for(let i=0;;i++) {
        const row=__profile(i);
        if(row===null)break;
        rows.push(row);
    }
    console.log("BEGIN",name,16,rows.length);
    for(const row of rows) console.log(row);
    console.log("END",name);
}
function check(v){if(!v)throw Error("invalid result")}
toggle("F",15);
const server=http.createServer((req,res)=>res.end(String(oxideRoute(req.url,42))));
await new Promise((ok,no)=>{server.once("error",no);server.listen(8123,"127.0.0.1",ok)});
const ping=async()=>{const r=await fetch(url);check(r.status===200 && await r.text()==="42")};
await bench("fetch",ping);
await bench("get",()=>new Promise((ok,no)=>http.get(url,r=>{
    let s="";r.on("data",c=>s+=c.toString());r.on("end",()=>{check(s==="42");ok()});r.on("error",no);
}).on("error",no)));
const idle=[];
for(const count of [1,4,8]){
    while(idle.length<count)await new Promise((ok,no)=>{
        const socket=net.connect(8123,"127.0.0.1",ok);
        socket.once("error",no);
        idle.push(socket);
    });
    await bench("idle"+count,ping);
}
for(const socket of idle)socket.destroy();
await new Promise(ok=>server.close(ok));
toggle();
await bench("file",async()=>{await writeFile(path,data);const b=await readFile(path);check(b.length===4096 && b[0]===42)});
await unlink(path);
await bench("stream",()=>new Promise((ok,no)=>{
    let n=0;
    const s=new PassThrough();
    s.on("error",no);s.on("data",c=>n+=c.length);s.on("end",()=>{check(n===32768);ok()});
    for(let j=0;j<8;j++)s.write(data);
    s.end();
}));
await bench("url",()=>{check(new URL(url+"?id=1").searchParams.get("id")==="1")});
await bench("path",()=>{check(join("/tmp","a","..","test.js")==="/tmp/test.js")});
await bench("buffer",()=>{check(Buffer.from(data.toString("base64"),"base64").length===4096)});
console.log("profile-ok");
