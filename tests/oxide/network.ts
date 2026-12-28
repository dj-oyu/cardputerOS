import {gzipSync} from "node:zlib";
import http from "node:http";
import https from "node:https";
import net, {type Socket} from "node:net";
import tls from "node:tls";
import fs from "node:fs/promises";

async function test(secure: boolean) {
    const read = (name:string) => fs.readFile("/sd/" + name, "utf8");
    const payload = new Array(3001).join("abc");
    const serverSide = (peer:Socket) => {
        let text = "";
        peer.setEncoding("utf8");
        peer.on("data", (data:string) => {
            text += data;
            if (text === payload) peer.end("reply");
        });
    };
    const server = secure ? tls.createServer({
        cert:await read("leaf.pem"),key:await read("leaf.key")
    },serverSide) : net.createServer(serverSide);
    const ca = secure ? await read("root.pem") : undefined;
    await new Promise<void>((resolve,reject) => {
        server.on("error", reject);
        server.listen(0,"127.0.0.1", () => {
            const port = server.address()!.port;
            const send = () => { client.write(payload); };
            const client = secure ? tls.connect({port,host:"127.0.0.1",servername:"localhost",ca},send)
                                  : net.connect(port,"127.0.0.1",send);
            let text = "";
            client.setEncoding("utf8");
            client.on("error",reject);
            client.on("data",(data:string)=>{text += data;});
            client.on("end",()=>{
                if(text!=="reply" || client.remotePort!==port) throw Error("echo");
                server.close(()=>resolve());
            });
        });
    });
    console.log(secure ? "tls-ok" : "tcp-ok");
}
async function web() {
    let complete: () => void;
    const server = http.createServer((req,res)=>{
        if(req.url==="/gzip" || req.url==="/broken") {
            if (String(req.headers["accept-encoding"]).indexOf("gzip")<0) {
                res.end("no compression");
                return;
            }
            const bytes=gzipSync(new Array(32769).join("a")+"!");
            res.setHeader("Content-Encoding","gzip");
            res.write(bytes.subarray(0,9));
            res.end(bytes.subarray(9,req.url==="/broken"?bytes.length-4:bytes.length));
            return;
        }
        if(req.url==="/stream") {
            const chunk=new Array(2049).join("a");
            for(let i=0;i<16;i++) res.write(chunk);
            complete=()=>res.end("!");
            return;
        }
        res.setHeader("Content-Type","application/json");
        res.write('{"n":');
        res.end("42}");
    });
    await new Promise<void>(ok=>server.listen(0,"127.0.0.1",ok));
    const url = "http://127.0.0.1:" + server.address()!.port + "/test";
    for (let i=0;i<2;i++) {
        const r=await fetch(url);
        if (r.status!==200 || (await r.json() as any).n!==42) throw Error("fetch");
    }
    const path="/sd/output.txt";
    await fs.writeFile(path,"old");
    const streamUrl=url.replace("/test","/stream");
    const ctl=new AbortController();
    const interrupted=await fetch(streamUrl);
    const pending=fs.writeFile(path,interrupted.body!,{signal:ctl.signal});
    await new Promise<void>(ok=>setTimeout(ok,80));
    if(await fs.readFile(path,"utf8")!=="old") throw Error("early publication");
    ctl.abort();
    try { await pending; throw Error("abort ignored"); }
    catch(e:any) { if(e.code!=="ABORT_ERR") throw e; }
    if(await fs.readFile(path,"utf8")!=="old") throw Error("lost original");
    console.log("rollback-ok");
    const download=await fetch(streamUrl);
    const writing=fs.writeFile(path,download.body!);
    complete!();
    await writing;
    if(!download.bodyUsed || (await fs.stat(path)).size!==32769) throw Error("stream length");
    const saved=await fs.readFile(path,"utf8");
    if(saved!==new Array(32769).join("a")+"!") throw Error("stream content");
    console.log("stream-ok");
    await fs.writeFile(path,"old");
    const broken=await fetch(url.replace("/test","/broken"));
    let failed=false;
    try { await fs.writeFile(path,broken.body!); } catch { failed=true; }
    if(!failed || await fs.readFile(path,"utf8")!=="old") throw Error("gzip rollback");
    const zipped=await fetch(url.replace("/test","/gzip"));
    await fs.writeFile(path,zipped.body!);
    if(await fs.readFile(path,"utf8")!==saved) throw Error("gzip output");
    console.log("gzip-ok");
    http.globalAgent.destroy();
    server.close();
    console.log("fetch-ok");
    const read = (name:string)=>fs.readFile("/sd/"+name,"utf8");
    const secure = https.createServer({cert:await read("leaf.pem"),key:await read("leaf.key")},
        (req,res)=>res.end("verified"));
    await new Promise<void>(ok=>secure.listen(0,"127.0.0.1",ok));
    const request = (ca:string)=>new Promise<string>((ok,fail)=>{
        https.get({host:"127.0.0.1",servername:"localhost",port:secure.address()!.port,ca},res=>{
            let text="";
            res.setEncoding("utf8");
            res.on("data",(chunk:string)=>{text+=chunk;});
            res.on("end",()=>ok(text));
        }).on("error",fail);
    });
    if(await request(await read("root.pem"))!=="verified") throw Error("https");
    try { await request(await read("wrong.pem")); throw Error("accepted wrong CA"); }
    catch(e:any) { if(e.code!=="CERT_UNTRUSTED") throw e; }
    https.globalAgent.destroy();
    secure.close();
    console.log("https-ok");
}
test(false).then(()=>test(true)).then(web).catch(e=>{console.log("network-failed",String(e),String(e.stack));throw e;});
