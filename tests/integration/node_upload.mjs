import http from "node:http";
import fs from "node:fs/promises";
import {once} from "node:events";
const check=(v,msg)=>{if(!v)throw Error("upload "+msg);};
const device=process.platform==="cardputeros";
const options={method:"POST",duplex:"half"};
let incomplete=0,completed=0;
const server=http.createServer((req,res)=>{
    let size=0;
    const parts=[];
    req.on("error",()=>{});
    if(req.url==="/early"){
        res.writeHead(413);
        res.end("too large");
        return;
    }
    req.on("data",bytes=>{
        if(req.url==="/large"){
            for(let i=0;i<bytes.length;i++)check(bytes[i]===((size+i)>>>14 & 255),"byte order");
        } else parts.push(bytes);
        size+=bytes.length;
    });
    req.on("end",()=>{
        if(req.url==="/broken")incomplete++;
        if(req.url==="/303" || req.url==="/307"){
            res.writeHead(Number(req.url.slice(1)),{Location:"/echo"});
            res.end("redirect");
            return;
        }
        completed++;
        if(req.method==="POST")check(req.headers["transfer-encoding"]==="chunked","chunked");
        res.end(req.url==="/large" ? String(size) : req.method+" "+Buffer.concat(parts).toString());
    });
});
server.listen(0,"127.0.0.1");
await once(server,"listening");
const url="http://127.0.0.1:"+server.address().port;
function body(){return new Response("日本語").body;}
try {
    let missing=false;
    try{new Request(url,{method:"POST",body:body()});}catch(e){missing=e instanceof TypeError;}
    check(missing,"duplex required");
    const req=new Request(url,{...options,body:body()});
    const copy=req.clone();
    check(req.duplex==="half" && await copy.text()==="日本語" && !req.bodyUsed,"clone");
    check(await (await fetch(req)).text()==="POST 日本語" && req.bodyUsed,"request");
    check(await fetch(req).catch(e=>e) instanceof TypeError,"single use");
    async function* words(){yield "one";yield new Uint8Array();yield Buffer.from("two");}
    check(await (await fetch(url,{...options,body:words()})).text()==="POST onetwo","iterable");
    check(await (await fetch(url+"/303",{...options,body:body()})).text()==="GET ","303");
    check(await fetch(url+"/307",{...options,body:body()}).catch(e=>e) instanceof TypeError,"307");
    console.log("request-stream-ok");
    const ac=new AbortController();
    let stopped=false;
    const blocked=new ReadableStream({pull(){setTimeout(()=>ac.abort(),10);},cancel(){stopped=true;}});
    const err=await fetch(url+"/broken",{...options,body:blocked,signal:ac.signal}).catch(e=>e);
    check(err.name==="AbortError","abort");
    if(device)check(stopped && !blocked.locked,"cancel pending read");
    const broken=Error("read failed");
    async function* faulty(){yield "prefix";throw broken;}
    const failure=await fetch(url+"/broken",{...options,body:faulty()}).catch(e=>e);
    check(failure===broken || failure.cause===broken,"producer error");
    check(!incomplete,"incomplete upload committed");
    if(device){
        let cancelled=false;
        const pending=new ReadableStream({cancel(){cancelled=true;}});
        const early=await fetch(url+"/early",{...options,body:pending});
        check(early.status===413 && await early.text()==="too large" && cancelled && !pending.locked,"early response");
        let released=false;
        async function* invalid(){try{yield null;}finally{released=true;}}
        const invalidResult=await fetch(url+"/broken",{...options,body:invalid()}).catch(e=>e);
        check(invalidResult instanceof TypeError && released,"invalid iterator");
    }
    console.log("upload-abort-ok");
    const count=192;
    async function* blocks(){
        const b=Buffer.alloc(16384);
        for(let i=0;i<count;i++)yield device ? b.fill(i) : Buffer.alloc(16384,i);
    }
    const path="/sd/source-upload.bin";
    if(device)await fs.writeFile(path,blocks());
    const input=device ? await fs.open(path) : null;
    const stream=input ? input.readableWebStream({autoClose:true}) : blocks();
    const response=await fetch(url+"/large",{...options,body:stream});
    check(await response.text()===String(count*16384),"length");
    if(device){
        check(!stream.locked && input.fd===-1,"release file");
        await fs.unlink(path);
    }
    check(!incomplete && completed===4,"request count");
    console.log("stream-upload-ok");
} finally {server.close();}
