import stream,{Readable,Writable,Duplex,isReadable,isWritable,isDisturbed,isErrored,
    getDefaultHighWaterMark as get,setDefaultHighWaterMark as set} from "node:stream";
import {finished} from "node:stream/promises";
import {createWriteStream,createReadStream,promises as fs} from "node:fs";
import {join} from "node:path";
import {tmpdir} from "node:os";
function check(ok,label) { if (!ok) throw Error("cork "+label); }
const device=process.platform==="cardputeros";
check(isReadable(null)===null && isWritable({})===null && !isDisturbed(null) && !isErrored(null),"null");
const bytes=get(false),objects=get(true);
try {
    const existing=new Readable({read(){}});
    set(false,1234);
    set(true,3);
    const d=new Duplex({read(){},writableObjectMode:true});
    check(d.readableHighWaterMark===1234 && d.writableHighWaterMark===3 &&
          existing.readableHighWaterMark===bytes && new Writable({highWaterMark:2}).writableHighWaterMark===2,"defaults");
    check(isReadable(d) && isWritable(d) && !isDisturbed(d),"duplex");
    d.destroy();
    check(!isReadable(d) && !isWritable(d) && isDisturbed(d) && !isErrored(d),"destroy");
    existing.destroy();
    let error;
    try { set(false,-1); } catch(e) { error=e; }
    check(error?.code==="ERR_OUT_OF_RANGE","range");
} finally { set(false,bytes);set(true,objects); }
const input=Readable.from([1,2]);
check(!isDisturbed(input) && isWritable(input)===null,"fresh");
check(input.read()===1 && input.readableDidRead && Readable.isDisturbed(input),"read");
await input.toArray();
check(!isReadable(input) && !input.readableAborted,"ended");
const body=new Response("text").body;
const reader=body.getReader();
check(isReadable(body) && !isDisturbed(body),"lock");
await reader.read();
check(isDisturbed(body),"body read");
await reader.read();
reader.releaseLock();
check(!isReadable(body) && !isErrored(body),"body done");
const cancelled=new Response("discard").body;
await cancelled.cancel();
check(isDisturbed(cancelled) && !isReadable(cancelled) && !isErrored(cancelled),"cancel");
const batches=[],callbacks=[];
const sink=new Writable({highWaterMark:2,writev(entries,done){
    batches.push(entries.map(entry=>entry.chunk.toString()).join(""));
    setImmediate(done);
}});
const completed=finished(sink);
check(isWritable(sink) && stream.isReadable(sink)===null,"sink");
sink.cork(); sink.cork();
check(sink.write("a",()=>callbacks.push(1)) && !sink.write("b",()=>callbacks.push(2)),"pressure");
sink.uncork();
check(sink.writableCorked===1 && sink.writableLength===2 && batches.length===0,"nested");
sink.uncork();
sink.cork();
sink.write("c",()=>callbacks.push(3));
sink.end("d");
await completed;
check(batches.join()==="ab,cd" && callbacks.join()==="1,2,3" && !sink.writableCorked &&
      !sink.writableLength && !isWritable(sink) && !sink.writableAborted,"order");
const bad=new Writable({writev(items,done){done(Error("fail"));}});
const failure=finished(bad).catch(e=>e);
const errors=[];
bad.cork();
bad.write("1",e=>errors.push(e));
bad.write("2",e=>errors.push(e));
bad.end();
const error=await failure;
check(isErrored(bad) && bad.writableAborted && error.message==="fail" && errors.length===2 &&
      errors.every(e=>e===error),"failure");
const dir=await fs.mkdtemp(join(tmpdir(),"vec-")),path=join(dir,"file");
try {
    await fs.writeFile(path,"old");
    const output=createWriteStream(path);
    const closed=finished(output);
    output.cork();
    const piece=Buffer.alloc(513,65);
    for (let i=0;i<97;i++) output.write(piece);
    if (device) check(await fs.readFile(path,"utf8")==="old","private");
    output.end("!");
    await closed;
    const src=createReadStream(path);
    check(isReadable(src) && !isDisturbed(src),"file");
    const result=Buffer.concat(await src.toArray());
    check(result.length===97*513+1 && result[16384]===65 && result.at(-1)===33 && isDisturbed(src),"blocks");
    if (device) {
        const stop=createWriteStream(path);
        const aborted=finished(stop).catch(e=>e);
        stop.cork();
        for (let i=0;i<90;i++) stop.write(piece);
        stop.uncork();
        stop.destroy(Error("stop"));
        check((await aborted).message==="stop" && (await fs.readFile(path)).equals(result),"rollback");
    }
} finally {await fs.rm(dir,{recursive:true});}
console.log("cork-ok");
