import web,{ReadableStream as Source,TransformStream as Filter,WritableStream as Sink} from "node:stream/web";
import shared from "stream/web";
const check=(ok,label)=>{if (!ok) throw Error("web "+label);};
check(web===shared && Source===ReadableStream && Filter===TransformStream && Sink===WritableStream,"exports");
const values=[];
let n=0,pending=0,peak=0;
const source=new Source({pull(c){if(n===32)c.close();else c.enqueue(n++);}});
const filter=new Filter({transform(v,c){c.enqueue(v*2);}});
const sink=new Sink({async write(v){
    pending++;
    peak=Math.max(peak,n-values.length);
    await Promise.resolve();
    values.push(v);
    pending--;
}});
await source.pipeThrough(filter).pipeTo(sink);
check(!source.locked && !sink.locked && !pending && values.length===32 &&
    values.every((v,i)=>v===i*2) && peak<=4,"flow "+peak);
const writer=new Sink().getWriter();
await writer.ready;
await writer.close();
await writer.closed;
writer.releaseLock();
const bytes=new Source({type:"bytes",pull(c){const r=c.byobRequest;r.view[0]=42;r.respond(1);c.close();}});
const reader=bytes.getReader({mode:"byob"});
const buffer=new Uint8Array(4);
const part=await reader.read(buffer);
check(buffer.byteLength===0 && part.value[0]===42 && part.value.length===1,"byob");
await reader.closed;
reader.releaseLock();
console.log("web-core-ok");
const res=new Response("日本語");
check(res.body instanceof Source && !res.bodyUsed,"response");
const byob=res.body.getReader({mode:"byob"});
const chunks=[];
for (;;) {
    const {value,done}=await byob.read(new Uint8Array(2));
    if(done)break;
    chunks.push(Buffer.from(value));
}
byob.releaseLock();
check(res.bodyUsed && Buffer.concat(chunks).toString()==="日本語","response byob");
const blob=new Blob(["split"]);
const [a,b]=blob.stream().tee();
check(await new Response(a).text()==="split" && await new Response(b).text()==="split","tee");
check(await blob.text()==="split","retain blob storage");
const locked=new Response("retry");
const holder=locked.body.getReader();
check(await locked.text().catch(e=>e) instanceof TypeError && !locked.bodyUsed,"locked");
holder.releaseLock();
check(await locked.text()==="retry","unlocked");
const ctrl=new AbortController();
let reason;
const stop=new Source({cancel(r){reason=r;}}).pipeTo(new Sink(),{signal:ctrl.signal});
ctrl.abort(Error("stop"));
check((await stop.catch(e=>e))===ctrl.signal.reason && reason===ctrl.signal.reason,"abort");
const fs=await import("node:fs/promises");
const device=process.platform==="cardputeros";
const input=device?"/sd/web-input":process.argv[1];
if(device)await fs.writeFile(input,Buffer.alloc(65539,65));
const expected=await fs.readFile(input);
const file=await fs.open(input);
await file.read(Buffer.alloc(1));
const stream=file.readableWebStream();
let code;
try{file.readableWebStream();}catch(err){code=err.code;}
check(code==="ERR_INVALID_STATE","handle locked");
const bytesReader=stream.getReader({mode:"byob"});
const first=await bytesReader.read(new Uint8Array(7).subarray(2,5));
check(first.value.length===3 && first.value.every((v,i)=>v===expected[i+1]),"file byob");
bytesReader.releaseLock();
const remaining=await (await import("node:stream/consumers")).buffer(stream);
check(remaining.length===expected.length-4 && remaining.every((v,i)=>v===expected[i+4]),"file cursor");
check(file.fd>=0,"keep open");
await file.close();
for(const cancel of [true,false]){
    const h=await fs.open(input);
    const r=h.readableWebStream({autoClose:true}).getReader({mode:"byob"});
    if(cancel)await r.cancel();
    else {
        let count=0;
        for(;;){
            const result=await r.read(new Uint8Array(8192));
            if(result.done)break;
            count+=result.value.length;
        }
        check(count===expected.length,"file eof");
    }
    await r.closed;
    r.releaseLock();
    check(h.fd===-1,"auto close "+cancel);
    await h.close();
}
const external=await fs.open(input);
const held=external.readableWebStream().getReader();
await external.close();
check((await held.read()).done,"external close");
held.releaseLock();
const pendingFile=await fs.open(input);
const pendingReader=pendingFile.readableWebStream({autoClose:true}).getReader({mode:"byob"});
const reading=pendingReader.read(new Uint8Array(32768));
// Let the stream pull and enqueue the worker request before cancellation.
await Promise.resolve();
await Promise.resolve();
await pendingReader.cancel();
check((await reading).done && pendingFile.fd===-1,"cancel during file read");
pendingReader.releaseLock();
await pendingFile.close();
if(device){
    await fs.unlink(input);
    const path="/sd/web-out";
    const stream=new Response("old").body.pipeThrough(new Filter());
    await fs.writeFile(path,stream);
    check(!stream.locked,"released");
    let sent=false;
    const broken=new Source({pull(c){
        if(sent)throw Error("truncated");
        sent=true;
        c.enqueue(new Uint8Array(32768));
    }});
    const err=await fs.writeFile(path,broken).catch(e=>e);
    check(err.message==="truncated" && !broken.locked && await fs.readFile(path,"utf8")==="old","rollback");
    await fs.unlink(path);
}
console.log("web-streams-ok");
