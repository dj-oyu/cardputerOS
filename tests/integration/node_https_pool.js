import https, {Agent} from "node:https";
import http from "node:http";
import fs from "node:fs/promises";
import assert from "node:assert/strict";
const root = "/sd/tools/node/";
const ca = await fs.readFile(root+"ca.pem");
const custom = await fs.readFile(root+"good.pem","utf8");
const other = await fs.readFile(root+"other.pem","utf8");
const revoked = await fs.readFile(root+"revoked.crl");
let connections = 0, calls = 0;
const server = https.createServer({keepAliveTimeout:30000},(req,res)=>{
    ++calls;
    if (req.url==="/timeout") return setTimeout(()=>res.end("ok"),150);
    if (req.method==="POST") {
        let body = "";
        req.setEncoding("utf8");
        req.on("data",chunk=>body+=chunk);
        req.on("end",()=>res.end(body));
        return;
    }
    res.end("ok");
});
server.on("secureConnection",()=>++connections);
server.on("clientError",()=>{});
server.on("tlsClientError",()=>{});
await new Promise(resolve=>server.listen(0,resolve));
const url = "https://localhost:"+server.address().port+"/";
const agent = new Agent({keepAlive:true,timeout:25000});
function probe(options = {}) {
    return new Promise((resolve,reject)=>{
        const req = https.get(url,{agent,...options}, res=>{
            let body = "";
            res.on("data",chunk=>body+=chunk);
            res.on("end",()=>body==="ok"?resolve(req.reusedSocket):reject(Error("bad body")));
        });
        req.on("error",reject);
    });
}
try {
    assert.equal(await probe(),false);
    assert.equal(await probe(),true);
    assert.equal(connections,1);
    // Replace with a different, still valid bundle. Reconnect before the
    // queued chunked request and deliver it exactly once.
    await fs.writeFile(root+"ca.pem",custom);
    await new Promise((resolve,reject)=>{
        const req = https.request(url,{agent,method:"POST"},res=>{
            let body = "";
            res.setEncoding("utf8");
            res.on("data",chunk=>body+=chunk);
            res.on("end",()=>body==="hello世界" && !req.reusedSocket ?
                resolve() : reject(Error("queued request")));
        });
        req.on("error",reject);
        req.write("hello");
        req.end("世界");
    });
    assert.equal(connections,2);
    assert.equal(calls,3);
    // Cancel between checkout and the next event-loop turn. No bytes
    // from this request may be flushed by the loader.
    const cancelled = https.get(url,{agent});
    assert(cancelled.reusedSocket);
    cancelled.destroy();
    await fs.writeFile(root+"ca.pem",ca);
    assert.equal(await probe(),false);
    assert.equal(calls,4);
    await assert.rejects(probe({agent:http.globalAgent}),TypeError);
    await assert.rejects(probe({rejectUnauthorized:false}),/verification/);
    await assert.rejects(probe({servername:"wrong.test"}),{code:"ERR_TLS_CERT_ALTNAME_INVALID"});
    await assert.rejects(probe({ca:other}),{code:"CERT_UNTRUSTED"});
    assert.equal(await probe({ca:custom}),false);
    assert.equal(await probe({ca:custom}),true);
    assert.equal(await probe(),true);
    assert.deepEqual(await Promise.all([probe(),probe({ca:custom})]),[true,true]);
    const before = calls;
    await fs.writeFile(root+"ca.pem",other);
    await assert.rejects(probe(),{code:"CERT_UNTRUSTED"});
    assert.equal(calls,before);
    assert.equal(await probe({ca:custom}),true);
    await fs.writeFile(root+"ca.pem",ca);
    assert.equal(await probe(),false);
    assert.equal(await probe(),true);
    await fs.writeFile(root+"ca.crl",revoked,{flag:"wx"});
    await assert.rejects(probe(),{code:"CERT_REVOKED"});
    await assert.rejects(probe({ca:custom}),{code:"CERT_REVOKED"});
    assert.equal(calls,before+3);
    await fs.unlink(root+"ca.crl");
    assert.equal(await probe(),false);
    await fs.writeFile(root+"ca.pem","invalid");
    await assert.rejects(probe(),{code:"ERR_TLS_TRUST_STORE"});
    await fs.writeFile(root+"ca.pem",ca);
    assert.equal(await probe({agent:false}),false);
    const start = connections;
    for (let i=0;i<2;i++) assert.equal(await (await fetch(url)).text(),"ok");
    assert.equal(connections,start+1);
    let timeouts=0;
    await new Promise((resolve,reject)=>{
        const req=https.get(url+"timeout",res=>{
            res.on("data",()=>{});
            res.once("end",resolve);
        });
        req.on("error",reject);
        req.setTimeout(45,()=>timeouts++);
    });
    assert.equal(timeouts,1);
    assert.equal(await (await fetch(url)).text(),"ok");
    assert.equal(connections,start+1);
    console.log("https-pool-ok",calls);
} finally {
    agent.destroy();
    https.globalAgent.destroy();
    server.close();
    server.closeAllConnections();
}
