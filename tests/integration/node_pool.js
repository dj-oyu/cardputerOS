import http, {Agent} from "node:http";
import net from "node:net";
import {once} from "node:events";
const check = (ok,name) => { if (!ok) throw Error("pool "+name); };
const wait = ms => new Promise(resolve=>setTimeout(resolve,ms));
let connections = 0;
let lastPeer;
const server = net.createServer(peer=>{
    lastPeer = peer;
    const id = ++connections;
    peer.on("error",()=>{});
    let input = "";
    peer.on("data",chunk=>{
        input += chunk.toString();
        if (!input.endsWith("\r\n\r\n")) return;
        const path = input.split(" ")[1];
        const closing = /connection: close/i.test(input) || path==="/close";
        input = "";
        const status = "HTTP/1.1 200 OK\r\n";
        const body = String(id);
        if (path==="/chunk") {
            peer.write(status+"Transfer-Encoding: chunked\r\n\r\n"+
                body.length.toString(16)+"\r\n"+body+"\r\n0\r\nX-Test: yes\r\n\r\n");
            return;
        }
        if (path==="/partial") return peer.end(status+"Content-Length: 99\r\n\r\nbad");
        const response = status + (closing?"Connection: close\r\n":"") +
            (path==="/short"?"Keep-Alive: timeout=1\r\n":"") +
            "Content-Length: "+body.length+"\r\n\r\n"+body;
        if (closing) peer.end(response);
        else peer.write(response+(path==="/extra"?"extra":""));
    });
});
server.listen(0,"127.0.0.1");
await once(server,"listening");
const port = server.address().port;
const base = "http://127.0.0.1:"+port;
const agent = new Agent({keepAlive:true,maxFreeSockets:1});
function request(path,owner=agent) {
    return new Promise((resolve,reject)=>{
        const req = http.get(base+path,{agent:owner},msg=>{
            let body="";
            msg.on("data",chunk=>body+=chunk.toString());
            msg.on("end",()=>resolve({body,req,msg}));
        });
        req.on("error",reject);
    });
}
const first = await request("/");
check(!first.req.reusedSocket && first.body==="1","initial");
for (let i=0;i<14;i++) {
    const r = await request(i%2?"/chunk":"/");
    check(r.req.reusedSocket && r.body==="1" && r.req.socket===first.req.socket,"reuse "+i);
    check(r.req.socket.listenerCount("data")===1 && r.req.socket.listenerCount("drain")===0,"handlers");
    first.req.destroy();
    first.msg.pause();
}
await request("/close");
check(!(await request("/extra")).req.reusedSocket,"close");
check(!(await request("/short")).req.reusedSocket,"extra bytes");
check(!(await request("/")).req.reusedSocket,"server timeout");
check(await request("/partial").then(()=>false,()=>true),"short response");
check(!(await request("/")).req.reusedSocket,"partial reuse");
check(!(await request("/",false)).req.reusedSocket,"agent false");
agent.destroy();
check(!Object.keys(agent.freeSockets).length,"cleanup");
const pair = await Promise.all([request("/"),request("/")]);
check(pair[0].req.socket!==pair[1].req.socket,"parallel requests");
check(Object.values(agent.freeSockets).flat().length===1,"idle cap");
agent.destroy();
const late = await request("/");
lastPeer.write("unsolicited");
await wait(30);
check(late.req.socket.destroyed && !(await request("/")).req.reusedSocket,"idle bytes");
agent.destroy();
const expiring = new Agent({keepAlive:true,timeout:25});
await request("/",expiring);
await wait(75);
check(!Object.keys(expiring.freeSockets).length,"timeout");
const a = await (await fetch(base+"/")).text();
const b = await (await fetch(base+"/chunk")).text();
check(a===b && Object.keys(http.globalAgent.freeSockets).length===1,"fetch reuse");
// Make the loopback peer idle too, so there is no unrelated referenced
// listener or connection masking a leak in the client pool.
check(lastPeer._pool(true),"idle peer");
server.close();
process.once("beforeExit",()=>{
    check(Object.keys(http.globalAgent.freeSockets).length===1,"exit waited for idle timer");
    console.log("pool-ok",connections);
});
