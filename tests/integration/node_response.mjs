import http from "node:http";
import {once} from "node:events";
const check=(ok,why)=>{if(!ok) throw Error("response "+why);};
function throws(C,fn) {
    try {fn();} catch(e){ if(e instanceof C)return; throw e; }
    throw Error("expected "+C.name);
}
for (const status of [199,600]) throws(RangeError,()=>new Response(null,{status}));
for (const status of [204,205,304]) {
    throws(TypeError,()=>new Response("",{status}));
    const r=new Response(null,{status});
    check(r.body===null && r.clone().body===null && await r.text()==="" &&
          (await r.bytes()).length===0 && !r.bodyUsed,"null body");
}
throws(TypeError,()=>new Response("ok",{statusText:"x\r\ny"}));
throws(TypeError,()=>Response.json(undefined));
throws(TypeError,()=>Response.json(null,{status:204}));
throws(RangeError,()=>Response.redirect("https://example.org",200));
const red=Response.redirect("https://example.org/a#b",307);
check(red.status===307 && red.body===null && red.headers.get("location")==="https://example.org/a#b","redirect");
throws(TypeError,()=>red.clone().headers.delete("location"));
const failed=Response.error().clone();
check(!failed.ok && failed.status===0 && failed.type==="error" && failed.body===null,"error");
throws(TypeError,()=>failed.headers.append("a","b"));
const custom=Response.json(null,{headers:{"content-type":"app/custom"}});
check(custom.headers.get("content-type")==="app/custom" && await custom.json()===null,"custom");
const r=Response.json({file:"日本語"},{status:201,statusText:"Saved"});
const lock=r.body.getReader();
throws(TypeError,()=>r.clone());
lock.releaseLock();
const c=r.clone();
check(c.headers.get("content-type")==="application/json" && c.status===201 && c.statusText==="Saved","json headers");
c.headers.set("x-a","yes");
check(!r.headers.has("x-a") && (await c.json()).file==="日本語" && !r.bodyUsed,"independent");
check((await r.json()).file==="日本語" && r.bodyUsed,"original");
throws(TypeError,()=>r.clone());
const original=Uint8Array.of(42);
const stream=new ReadableStream({start(c){c.enqueue(original);c.close();}});
const one=new Response(stream),two=one.clone();
(await one.bytes())[0]=0;
check((await two.bytes())[0]===42 && original[0]===42,"no alias");
let control;
const streamed=new Response(new ReadableStream({start(c){control=c;}}));
const branch=streamed.clone();
const failure=Error("truncated");
const reads=[streamed,branch].map(response=>response.text().catch(e=>e));
control.enqueue(Uint8Array.of(65));
control.error(failure);
check((await Promise.all(reads)).every(e=>e===failure),"both branches fail");
const empty=new Response("");
check(empty.body!==null && await empty.text()==="" && empty.bodyUsed,"zero-length stream");
check(await empty.text().catch(e=>e) instanceof TypeError,"single use");
const buffered=new Response("ready");
const read=buffered.text();
check(buffered.bodyUsed,"synchronous claim");
throws(TypeError,()=>buffered.clone());
check(await buffered.bytes().catch(e=>e) instanceof TypeError && await read==="ready","exclusive read");
const large="ab".repeat(17000);
const blob=new Blob([large]);
check(await new Response(blob).text()===large && await blob.text()===large,"multi-block cursor");
console.log("response-static-ok");
const server=http.createServer((req,res)=>{
    if(req.url==="/empty"){res.writeHead(204);res.end();return;}
    if(req.url==="/go"){res.writeHead(302,{Location:"/data"});res.end();return;}
    res.writeHead(200,{"set-cookie":["a=b","c=d"]});
    if(req.method!=="HEAD")res.write("abc");
    res.end();
});
server.listen(0,"127.0.0.1");
await once(server,"listening");
const url="http://127.0.0.1:"+server.address().port;
try{
    const head=await fetch(url+"/go",{method:"HEAD"});
    check(head.redirected && head.body===null && !head.bodyUsed,"head");
    check((await fetch(url+"/empty")).body===null,"204");
    const a=await fetch(url+"/go"),b=a.clone();
    check(b.type==="basic" && b.redirected && b.url===url+"/data" && b.headers.getSetCookie().length===2,"network");
    throws(TypeError,()=>b.headers.set("x","y"));
    const cancel=a.body.cancel();
    check(await b.text()==="abc","cancel sibling");
    await cancel;
    check(a.bodyUsed && b.bodyUsed,"network used");
} finally {server.close();}
console.log("response-ok");
