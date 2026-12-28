import assert from "node:assert/strict";
import net from "node:net";
import http from "node:http";
import https from "node:https";
import {once} from "node:events";
import {setTimeout as delay} from "node:timers/promises";

let stage="tcp";
const watchdog=setTimeout(()=>{throw Error("timeout test stalled: "+stage)},5000);
const tcp = net.createServer();
tcp.listen(0);
await once(tcp,"listening");
const accepted = once(tcp,"connection");
const c = net.connect({port:tcp.address().port,timeout:500});
const [peer] = await accepted;
assert.equal(c.timeout,500);
assert.throws(()=>c.setTimeout(-1),{code:"ERR_OUT_OF_RANGE"});
assert.throws(()=>c.setTimeout("1"),{code:"ERR_INVALID_ARG_TYPE"});
const forbidden=()=>{throw Error("stale timeout")};
assert.equal(c.setTimeout(1,forbidden).setTimeout(0,forbidden),c);
let clientTicks=0, peerTicks=0;
c.on("timeout",()=>clientTicks++);
peer.on("timeout",()=>peerTicks++);
c.setTimeout(150);
peer.setTimeout(150);
for (let i=0;i<5;i++) {
    await delay(45);
    const rx=once(peer,"data");
    c.write("x");
    await rx;
}
assert.equal(clientTicks+peerTicks,0);
await Promise.all([once(c,"timeout"),once(peer,"timeout")]);
assert(!c.destroyed && !peer.destroyed);
assert.equal(clientTicks+peerTicks,2);
const more=once(c,"data");
peer.write("still connected");
await more;
await once(c,"timeout");
assert.equal(clientTicks,2);
c.setTimeout(0);
c.end();
await once(c,"close");
tcp.close();

let resTimeouts=0, reqTimeouts=0, serverTimeouts=0, bodyTimeouts=0;
const server=http.createServer((req,res)=>{
    switch (req.url) {
        case "/request":
            setTimeout(()=>res.end("ok"),150);
            break;
        case "/response":
            res.write("o");
            setTimeout(()=>res.end("k"),150);
            break;
        case "/server":
            res.setTimeout(40,()=>{
                resTimeouts++;
                res.end("ok");
            });
            break;
        case "/body":
            req.setTimeout(40,()=>{ bodyTimeouts++; });
            req.on("end",()=>res.end("ok"));
            break;
        default: setTimeout(()=>res.end("ok"),100);
    }
});
server.setTimeout(1500,()=>serverTimeouts++);
server.listen(0);
await once(server,"listening");
const url="http://127.0.0.1:"+server.address().port;
const agent=new http.Agent({keepAlive:true});
let previous, responseTimeouts=0;
async function get(path,timeout) {
    stage=path;
    const req=http.get(url+path,{agent,timeout});
    if (path==="/request") req.once("timeout",()=>reqTimeouts++);
    else req.on("timeout",forbidden);
    let text="";
    await new Promise((resolve,reject)=>{
        req.once("error",reject);
        req.once("response",res=>{
            if (path==="/response") res.setTimeout(40,()=>responseTimeouts++);
            res.on("data",b=>text+=b);
            res.once("end",resolve);
        });
    });
    assert.equal(text,"ok");
    if (previous) {
        assert(req.reusedSocket);
        assert.equal(previous.socket,req.socket);
        previous.setTimeout(1,forbidden);
    }
    previous=req;
}
await get("/request",40);
assert.equal(reqTimeouts,1);
await get("/response");
assert.equal(responseTimeouts,1);
await get("/server");
assert.equal(resTimeouts,1);
await get("/reuse");
stage="post";
const post=http.request(url+"/body",{agent,method:"POST"});
post.write("first");
await delay(100);
const finished=new Promise((resolve,reject)=>{
    post.on("error",reject);
    post.on("response",res=>res.once("end",resolve));
});
post.end("last");
await finished;
assert.equal(bodyTimeouts,1);
assert.equal(serverTimeouts,2);
assert.equal(post.socket.listenerCount("timeout"),0);
agent.destroy();
server.close();

stage="silent";
const silent=http.createServer(()=>{});
silent.setTimeout(40);
silent.listen(0);
await once(silent,"listening");
const idle=net.connect(silent.address().port);
await new Promise(resolve=>{
    idle.on("error",err=>assert.equal(err.code,"ECONNRESET"));
    idle.once("close",resolve);
});
silent.close();
stage="destroy";
const stalled=net.createServer(socket=>socket.on("error",()=>{}));
stalled.listen(0);
await once(stalled,"listening");
const reason=Error("deadline");
const abandoned=http.get({host:"127.0.0.1",port:stalled.address().port,agent:false});
const events=[];
await new Promise(resolve=>{
    abandoned.setTimeout(40,()=>{
        assert.equal(abandoned.destroy(reason),abandoned);
        events.push("timeout");
    });
    abandoned.on("error",err=>{
        assert.equal(err,reason);
        events.push("error");
    });
    abandoned.once("close",()=>{events.push("close");resolve();});
});
assert.deepEqual(events,["timeout","error","close"]);
stage="signal";
const target={host:"127.0.0.1",port:stalled.address().port,agent:false};
assert.throws(()=>http.request({...target,signal:{}}),{code:"ERR_INVALID_ARG_TYPE"});
for (const web of [http,https]) {
    const controller=new AbortController();
    const pending=web.get({...target,signal:controller.signal});
    const failed=new Promise((resolve,reject)=>{
        let count=0;
        pending.on("error",error=>{
            if (error.code!=="ABORT_ERR" || error.cause!==reason) reject(error);
            count++;
        });
        pending.once("close",()=>resolve(count));
    });
    controller.abort(reason);
    controller.abort();
    assert.equal(pending.destroyed,true);
    assert.equal(await failed,1);
}
const legacy=http.request(target);
const order=[];
const closed=new Promise(resolve=>{
    legacy.on("abort",()=>order.push("abort"));
    legacy.once("close",()=>{order.push("close");resolve();});
});
legacy.abort();
legacy.abort();
await closed;
assert.equal(legacy.aborted,true);
assert.deepEqual(order,["abort","close"]);
stalled.close();
clearTimeout(watchdog);
console.log("timeouts-ok");
