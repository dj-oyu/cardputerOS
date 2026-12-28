import http from "node:http";
import {once} from "node:events";
function check(ok,key) { if (!ok) throw Error("headers "+key); }
function rejects(fn,code) {
    try { fn(); } catch(e) { if (e.code===code) return; throw e; }
    throw Error("expected "+code);
}
const cookies=["a=1; Expires=Wed, 21 Oct 2037 07:28:00 GMT","b=2"];
const server=http.createServer((req,res)=>{
    if (req.url==="/form") {
        const chunks=[];
        req.on("data",chunk=>chunks.push(chunk));
        req.on("end",()=>{
            const data=Buffer.concat(chunks);
            check(data.length===Number(req.headers["content-length"]),"multipart length");
            check(data.includes('name="tags"\r\n\r\nfirst\r\n') && data.includes('filename="file.bin"'),"multipart fields");
            res.setHeader("content-type",req.headers["content-type"]);
            res.end(data);
        });
        return;
    }
    if (req.url==="/upload") {
        let size=0;
        req.on("data",chunk=>{
            for (const byte of chunk) check(byte===(size++ & 255),"upload order");
        });
        req.on("end",()=>{
            check(size===65539 && Number(req.headers["content-length"])===size,"upload length");
            res.setHeader("content-type",req.headers["content-type"]);
            res.end("received");
        });
        return;
    }
    if (req.url==="/cookies") {
        res.setHeaders(new Headers([["set-cookie",cookies[0]],["set-cookie",cookies[1]]]));
        return res.end("cookies");
    }
    check(req.headers.cookie==="a=1; b=2","joined cookie");
    check(req.headers["x-raw"]==="one, two" && req.rawHeaders.includes("X-Raw"),"raw name");
    check(req.headersDistinct["x-raw"].join("|")==="one|two","distinct");
    check(!req.headers["x-remove"],"removed");
    req.on("end",()=>{
        check(req.trailers["x-sum"]==="3" && req.rawTrailers[0]==="X-Sum","request trailers");
        res.setHeader("X-Override","old").setHeader("Set-Cookie",cookies);
        res.setHeaders(new Map([["X-Flag",12]]));
        check(res.getHeader("x-flag")===12,"number");
        res.writeHead(201,"Saved",["X-Override","new","Trailer","X-Final"]);
        rejects(()=>res.removeHeader("x-flag"),"ERR_HTTP_HEADERS_SENT");
        res.addTrailers({"X-Final":["one","two"]});
        res.end("result");
    });
    req.resume();
});
server.listen(0,"127.0.0.1");
await once(server,"listening");
const url="http://127.0.0.1:"+server.address().port;
try {
    await new Promise((resolve,reject)=>{
        const req=http.request(url,{method:"POST",headers:{Cookie:["a=1","b=2"],Trailer:"X-Sum"}},res=>{
            check(res.statusMessage==="Saved" && res.headers["x-override"]==="new","writeHead");
            check(res.headers["set-cookie"].join("|")===cookies.join("|"),"set-cookie");
            check(res.headersDistinct["set-cookie"].length===2,"cookies distinct");
            res.on("end",()=>{
                check(res.trailers["x-final"]==="one, two" &&
                      res.trailersDistinct["x-final"].join("|")==="one|two","response trailers");
                resolve();
            });
            res.resume();
        });
        req.on("error",reject);
        req.setHeader("X-Raw","one").appendHeader("x-raw",["two"]);
        req.setHeader("X-Remove","test");
        check(req.hasHeader("X-REMOVE") && req.getHeaderNames().includes("x-remove"),"lookup");
        check(req.getRawHeaderNames().includes("X-Raw"),"casing");
        const snapshot=req.getHeaders();
        check(Object.getPrototypeOf(snapshot)===null && snapshot["x-raw"]===req.getHeader("x-raw"),"shallow");
        req.removeHeader("X-Remove");
        rejects(()=>req.setHeader("a b","x"),"ERR_INVALID_HTTP_TOKEN");
        rejects(()=>req.appendHeader("x","a\r\nbad"),"ERR_INVALID_CHAR");
        rejects(()=>req.setHeader("x",undefined),"ERR_HTTP_INVALID_HEADER_VALUE");
        if (process.platform==="cardputeros") {
            const changing=["safe"];
            req.setHeader("X-Mutable",changing);
            changing.push("bad\nvalue");
            rejects(()=>req.flushHeaders(),"ERR_INVALID_CHAR");
            check(!req.headersSent,"reject before write");
            req.removeHeader("X-Mutable");
        }
        req.flushHeaders();
        check(req.headersSent,"flush");
        rejects(()=>req.setHeader("x","late"),"ERR_HTTP_HEADERS_SENT");
        req.write("abc");
        req.addTrailers({"X-Sum":"3"});
        req.end();
    });
    const response=await fetch(url+"/cookies");
    const list=response.headers.getSetCookie();
    list.length=0;
    check(response.headers.getSetCookie().join("|")===cookies.join("|"),"fetch cookies");
    check(await response.text()==="cookies","fetch body");
    const payload=Buffer.alloc(65539);
    for (let i=0;i<payload.length;i++) payload[i]=i;
    const body=new Blob([payload],{type:"Application/Octet-Stream"});
    payload.fill(0);
    const uploaded=await fetch(url+"/upload",{method:"POST",body});
    const result=await uploaded.blob();
    check(result.type===body.type && await result.text()==="received","blob response");
    const form=new FormData();
    form.append("tags","first");
    form.append("data",body,"file.bin");
    form.append("tags","二");
    const request=new Request(url+"/form",{method:"POST",body:form});
    form.set("tags","later");
    const copy=request.clone();
    check((await copy.formData()).get("tags")==="first" && copy.bodyUsed && !request.bodyUsed,"request clone");
    const reply=await (await fetch(request)).formData();
    check(request.bodyUsed,"transferred");
    let refused=false;
    try { await request.formData(); } catch(e) { refused=e instanceof TypeError; }
    check(refused,"transferred body cannot be read");
    check(reply.getAll("tags").join()==="first,二","multipart snapshot");
    const file=reply.get("data");
    check(file.name==="file.bin" && file.size===65539 && file.type===body.type,"multipart file");
    let at=0;
    for (const byte of await file.bytes()) check(byte===(at++ & 255),"multipart bytes");
} finally { server.close(); }
console.log("headers-ok");
