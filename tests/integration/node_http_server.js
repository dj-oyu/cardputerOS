import http from "node:http";
import net from "node:net";
import {once} from "node:events";
const check = (ok,label) => { if (!ok) throw Error("server " + label); };
const seen = [];
let connections=0;
const server = http.createServer({keepAliveTimeout:5000},(req,res)=>{
    let body = "";
    req.on("data",bytes=>body+=bytes.toString());
    req.on("end",()=>{
        seen.push(req.url);
        res.setHeader("X-N",seen.length);
        if (req.url==="/binary") {
            res.write(Uint8Array.of(255));
            return res.end(Uint8Array.of(255));
        }
        if (req.url==="/slow") return setTimeout(()=>res.end("delayed"),30);
        if (req.url==="/echo") {
            res.write("echo:");
            return res.end(body);
        }
        res.end("seen:"+seen.join(","));
    });
});
server.on("connection",()=>connections++);
server.listen(0,"127.0.0.1");
await once(server,"listening");
const port = server.address().port;
async function connect() {
    const sock = net.connect(port,"127.0.0.1");
    sock.on("error",()=>{});
    await once(sock,"connect");
    return sock;
}
function get(path,mode="keep-alive") {
    return "GET "+path+" HTTP/1.1\r\nHost: z\r\nConnection: "+mode+"\r\n\r\n";
}
const first = await connect();
let text="";
first.on("data",bytes=>{
    text+=bytes.toString();
    if (text.endsWith("seen:/first")) first.write(get("/second","close"));
});
first.write(get("/first"));
await once(first,"end");
check(text.includes("connection: keep-alive\r\n") && text.includes("X-N: 2\r\n") &&
      text.endsWith("seen:/first,/second") && connections===1,"sequential");
const piped = await connect();
let output="";
piped.on("data",bytes=>output+=bytes.toString());
piped.write(get("/slow")+"POST /echo HTTP/1.1\r\nHost: z\r\nConnection: close\r\n"+
    "Transfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n0\r\n\r\n");
await once(piped,"end");
check(output.includes("delayedHTTP/1.1 200") && output.includes("echo:") &&
    output.endsWith("3\r\nabc\r\n0\r\n\r\n"),"ordered pipeline");
const url = "http://127.0.0.1:"+port;
server.maxRequestsPerSocket=2;
const start=connections;
for(let i=0;i<3;i++) {
    const result=await fetch(url+"/echo",{method:"POST",body:"payload"+i});
    check(await result.text()==="echo:payload"+i,"fetch "+i);
}
check(connections===start+2,"request limit");
await new Promise((resolve,reject)=>{
    http.get(url+"/binary",res=>{
        let encoded="";
        res.setEncoding("base64url");
        if (res.readableEncoding!=="base64url") throw Error("response encoding");
        res.on("data",s=>encoded+=s);
        res.on("end",()=>encoded==="__8" ? resolve() : reject(Error("body decoder "+encoded)));
    }).on("error",reject);
});
const active=await connect();
const pending=once(active,"data");
const started=once(server,"request");
active.write(get("/slow"));
await started;
server.closeIdleConnections();
await pending;
check(!active.destroyed,"active response");
const closed=new Promise(resolve=>active.once("close",resolve));
server.closeAllConnections();
await closed;
check(active.destroyed,"close all");
server.keepAliveTimeout=30;
server.keepAliveTimeoutBuffer=5;
const idle=await connect();
const expired = new Promise(resolve=>idle.once("close",resolve));
idle.write(get("/idle"));
await expired;
check(idle.destroyed,"idle timeout");
// Complete, split and more than 32 fields must use identical framing.
for (const [fields,split] of [[1,false],[1,true],[33,false]]) {
    const client=await connect();
    let answer="";
    client.on("data",chunk=>answer+=chunk.toString());
    const done=once(client,"end");
    const head="POST /echo HTTP/1.1\r\nHost: z\r\nConnection: close\r\n"+
        "X-Test:\t abc \t\r\n".repeat(fields)+"Content-Length: 3\r\n\r\nxyz";
    if (split) {
        client.write(head.slice(0,12));
        await new Promise(resolve=>setTimeout(resolve,10));
        client.write(head.slice(12));
    } else client.write(head);
    await done;
    check(answer.includes("xyz"),"request head "+fields+" "+split);
}
for (const bad of ["Host: other","Bad Name: x","X-Bad: a\rb","Content-Length: 2\r\nContent-Length: 2"]) {
    const client=await connect();
    const failure=once(server,"clientError");
    client.write("GET / HTTP/1.1\r\nHost: z\r\n"+bad+"\r\n\r\n");
    await failure;
    client.destroy();
}
server.headersTimeout=40;
server.requestTimeout=100;
const partial=await connect();
const stalled=once(server,"clientError");
partial.write("POST /echo HTTP/1.1\r\nHost: z\r\nContent-Length: 4\r\n\r\nx");
check((await stalled)[0].code==="ERR_HTTP_REQUEST_TIMEOUT","body timeout");
const incomplete=await connect();
const timedOut=once(server,"clientError");
incomplete.write("GET / HTTP/1.1\r\nHo");
const [err]=await timedOut;
check(err.code==="ERR_HTTP_REQUEST_TIMEOUT","header timeout "+err.code);
server.close();
console.log("server-keepalive-ok");
