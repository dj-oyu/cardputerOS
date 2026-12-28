// Exercise the real Response body cursor and the VM's generator independently.
// The same script runs on the standard Node image and the Oxide diagnostic.
import http from "node:http";
import {gzipSync} from "node:zlib";

const samples=32;
const mark=globalThis.__mark;
async function measure(name,run) {
    const times=new Uint32Array(samples);
    for (let i=0;i<8;i++) await run();
    mark?.(-1);
    for (let i=0;i<samples;i++) {
        mark?.(0);
        const start=performance.now();
        await run();
        times[i]=Math.round((performance.now()-start)*1000);
        mark?.(99);
    }
    times.sort();
    console.log("iteration-us",name,(times[15]+times[16])/2,times[30]);
    if (mark) for (let i=0;i<samples;i++) console.log("sample",name,i,mark(100+i));
}

const blocks=Array.from({length:32},(_,i)=>Uint8Array.of(i,255-i));
function verify(value,i) {
    if (value.length!==2 || value[0]!==i || value[1]!==255-i) throw Error("block "+i);
}
async function* generate(consume) {
    for (const block of blocks) yield consume ? await new Response(block).bytes() : block;
}
async function iterate(consume) {
    let i=0;
    for await (const block of generate(consume)) verify(block,i++);
    if (i!==blocks.length) throw Error("incomplete iteration");
}
await measure("cursor",async()=>{
    let i=0;
    for (const block of blocks) verify(await new Response(block).bytes(),i++);
});
await measure("generator",()=>iterate(false));
await measure("combined",()=>iterate(true));

const compressed=gzipSync("42");
const route=globalThis.oxideRoute;
if (route) toggle("F",15);
let gzip=false,connections=0;
const server=http.createServer((req,res)=>{
    const value=route ? route(req.url,42) : 42;
    if (value!==42 || req.url!=="/ping") throw Error("route");
    if (gzip) res.setHeader("Content-Encoding","gzip");
    res.end(gzip ? compressed : String(value));
});
server.on("connection",()=>connections++);
await new Promise((ok,no)=>{server.once("error",no);server.listen(8123,"127.0.0.1",ok)});
try {
    for (gzip of [false,true]) {
        await measure(gzip ? "fetch-gzip" : "fetch",async()=>{
            const r=await fetch("http://127.0.0.1:8123/ping");
            if (r.status!==200 || await r.text()!=="42") throw Error("response");
        });
    }
    if (connections!==1) throw Error("connection reuse");
} finally {
    await new Promise(ok=>server.close(ok));
    if (route && !toggle().endsWith(" 0")) throw Error("Oxide leak");
}
console.log("iteration-ok");
