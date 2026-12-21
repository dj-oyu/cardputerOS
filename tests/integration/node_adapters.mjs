import {Readable,Writable,Duplex,PassThrough} from "node:stream";
import {pipeline,finished} from "node:stream/promises";
import {createReadStream,createWriteStream} from "node:fs";
import fs from "node:fs/promises";
const check=(value,message)=>{if(!value)throw Error("adapter "+message);};
const items=[];
const input=Readable.from([1,2,3]);
const output=new Writable({objectMode:true,highWaterMark:1,write(value,enc,done){
    queueMicrotask(()=>{items.push(value);done();});
}});
await Readable.toWeb(input).pipeTo(Writable.toWeb(output));
check(items.join()==="1,2,3" && output.writableFinished,"object mode");
const original=Buffer.from("abcdef");
const src=Readable.toWeb(Readable.from([original.subarray(1,4)],{objectMode:false}),{type:"bytes"});
const reader=src.getReader({mode:"byob"});
const bytes=await reader.read(new Uint8Array(4));
check(Buffer.from(bytes.value).toString()==="bcd" && original.toString()==="abcdef","shared bytes");
check((await reader.read(new Uint8Array(1))).done,"byob eof");
reader.releaseLock();
const data=[];
const sink=new WritableStream({write(v){data.push(v);},close(){data.push(null);}});
const stream=Writable.fromWeb(sink,{decodeStrings:false});
check(sink.locked,"writer lock");
stream.write("日本語");
stream.end("end");
await finished(stream);
check(data[0]==="日本語" && data[1]==="end" && data[2]===null,"strings");
const web=new ReadableStream({start(c){c.enqueue(17);c.close();}});
const node=Readable.fromWeb(web,{objectMode:true});
check(web.locked,"reader lock");
const result=[];
await pipeline(node,Writable.fromWeb(new WritableStream({write(n){result.push(n);}}),{objectMode:true}));
check(result.join()==="17","pipeline");
const error=Error("aborted");
let reason;
const canceled=Writable.fromWeb(new WritableStream({abort(e){reason=e;}}));
const done=finished(canceled).catch(e=>e);
canceled.destroy(error);
check(await done===error && reason===error,"abort");
const failed=Writable.fromWeb(new WritableStream({write(){throw error;}}));
const failure=finished(failed).catch(e=>e);
failed.write("fail");
check(await failure===error,"sink error");
console.log("adapters-core-ok");
const pair=Duplex.toWeb(new PassThrough({objectMode:true,highWaterMark:1}));
const echoed=[];
await Promise.all([
    Readable.toWeb(Readable.from([2,5,9])).pipeTo(pair.writable),
    pair.readable.pipeTo(new WritableStream({write(n){echoed.push(n);}}))
]);
check(echoed.join()==="2,5,9","duplex to web");
const transform=new TransformStream({transform(n,c){c.enqueue(n*3);}});
const duplex=Duplex.fromWeb(transform,{objectMode:true,highWaterMark:1});
check(transform.readable.locked && transform.writable.locked,"pair lock");
const tripled=[];
await pipeline(Readable.from([2,5,9]),duplex,
    new Writable({objectMode:true,write(n,enc,done){tripled.push(n);done();}}));
check(tripled.join()==="6,15,27","duplex from web");
let canceledRead,abortedWrite;
const both=Duplex.fromWeb({
    readable:new ReadableStream({cancel(e){canceledRead=e;}}),
    writable:new WritableStream({abort(e){abortedWrite=e;}})
});
const stopped=finished(both).catch(e=>e);
both.destroy(error);
check(await stopped===error && canceledRead===error && abortedWrite===error,"cancel both");
console.log("adapters-duplex-ok");
if(process.platform==="cardputeros"){
    const path="/sd/adapter.bin",target=path+".bak";
    const block=Buffer.alloc(32768,65);
    await fs.writeFile(path,block);
    await Readable.toWeb(createReadStream(path,{highWaterMark:4096})).pipeTo(
        Writable.toWeb(createWriteStream(target,{highWaterMark:2048})));
    check((await fs.readFile(target)).equals(block),"file pipe");
    const writer=Writable.toWeb(createWriteStream(target,{highWaterMark:1})).getWriter();
    await writer.write(Buffer.from("partial"));
    check((await fs.readFile(target)).equals(block),"stage hidden");
    await writer.abort(error);
    check((await fs.readFile(target)).equals(block),"rollback");
    let sent=false;
    const broken=new ReadableStream({pull(c){
        if(sent)throw error;
        sent=true;
        c.enqueue(Buffer.from("truncated"));
    }});
    const staged=createWriteStream(target,{highWaterMark:1});
    check(await broken.pipeTo(Writable.toWeb(staged)).catch(e=>e)===error,"pipe error");
    check(staged.closed && (await fs.readFile(target)).equals(block),"pipe rollback");
    await fs.unlink(path);
    await fs.unlink(target);
}
console.log("adapters-ok");
