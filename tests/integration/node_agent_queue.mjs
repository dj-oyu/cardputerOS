import http from "node:http";
import {once} from "node:events";
import {AsyncLocalStorage} from "node:async_hooks";
const local=new AsyncLocalStorage();
const seen=[];
const peers=new Set();
async function listen() {
    const server=http.createServer((req,res)=>{
        peers.add(req.socket);
        let body="";
        req.on("data",chunk=>body+=chunk.toString());
        req.on("end",()=>{
            seen.push(req.url+body);
            res.end("ok");
        });
    });
    server.listen(0,"127.0.0.1");
    await once(server,"listening");
    return server;
}
const first=await listen(), second=await listen();
const agent=new http.Agent({keepAlive:true,maxSockets:1,maxTotalSockets:1,timeout:0});
function send(server,path,signal,pool=agent) {
    return local.run(path,()=>new Promise((resolve,reject)=>{
        const req=http.request({agent:pool,host:"127.0.0.1",port:server.address().port,path,signal,
            method:"POST"},res=>{
            if (local.getStore()!==path || pool.totalSocketCount>pool.maxTotalSockets) reject(Error("context or limit "+path));
            res.on("data",()=>{});
            res.on("end",()=>resolve(req.reusedSocket));
        });
        req.on("error",reject);
        if (path==="/two") {
            if (req.socket!=null) reject(Error("allocated while queued"));
            if (req.write("A")) req.end("B");
            else req.once("drain",()=>req.end("B"));
        } else req.end();
    }));
}
try {
    const ctrl=new AbortController();
    const a=send(first,"/one");
    const b=send(first,"/drop",ctrl.signal).catch(e=>e.code);
    const c=send(first,"/two");
    if (Object.values(agent.requests)[0]?.length!==2) throw Error("queue");
    ctrl.abort();
    const results=await Promise.all([a,b,c]);
    if (results.join()!=="false,ABORT_ERR,false" || peers.size!==1) throw Error("reuse "+results);
    if (process.platform==="cardputeros" && await send(second,"/three")) throw Error("origin");
    if (seen.join()!=="/one,/twoAB"+(process.platform==="cardputeros"?",/three":"") ||
        Object.keys(agent.requests).length) throw Error("order "+seen);
    agent.destroy();
    for (const limit of [1,2]) {
        const pool=new http.Agent({maxSockets:1,maxTotalSockets:limit});
        try {
            const all=Promise.all([send(first,"/a",undefined,pool),send(first,"/b",undefined,pool),
                                   send(second,"/c",undefined,pool)]);
            if (pool.totalSocketCount!==limit || Object.keys(pool.requests).length!==3-limit)
                throw Error("independent limits "+limit);
            await all;
            if (Object.keys(pool.requests).length) throw Error("waiting after close");
        } finally { pool.destroy(); }
    }
} finally {
    agent.destroy();
    first.close();
    second.close();
}
console.log("agent-queue-ok");
