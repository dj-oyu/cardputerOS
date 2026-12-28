import {Readable,Writable,Transform,Duplex,PassThrough} from "node:stream";
import {once,getEventListeners} from "node:events";
import {pipeline,finished} from "node:stream/promises";
import {createWriteStream,promises as fs} from "node:fs";

function check(ok,label) { if (!ok) throw Error(label); }

// One input expands beyond the entire VM budget. Only generate the next
// block when the consumer requests more, including for the final flush.
let pending, generated=0, received=0, peak=0;
const output=new Transform({
    readableHighWaterMark:8192,
    transform(input,encoding,done) {
        pending=done;
        this._read(8192);
    },
    read(size) {
        check(size===8192 && this.readableLength===0,"early read");
        if (generated===384) { pending(); return; }
        const chunk=Buffer.alloc(size,generated++ & 255);
        check(!this.push(chunk),"output pressure");
        peak=Math.max(peak,this.readableLength);
    },
    flush(done) {
        this.push("tail");
        pending=done;
        // Receiving the tail must not depend on this callback completing.
    }
});
const sink=new Writable({highWaterMark:1,write(chunk,enc,done){
    if (received===384) {
        check(chunk.toString()==="tail","flush");
        pending();
    } else {
        check(generated===received+1 && chunk.length===8192 &&
              chunk[0]===(received&255) && chunk[8191]===chunk[0],"read ahead");
    }
    received++;
    if (received%64===0) setTimeout(done,1);
    else done();
}});
await pipeline(Readable.from(["one"]),output,sink);
check(received===385 && peak===8192 && !output.readableLength,"bounded expansion");
console.log("expand-ok",generated,peak);

const source=Readable.from(["x"]);
let finish;
const split=new Transform({objectMode:true,transform(item,enc,done){
    finish=done;
    for (let i=0;i<80;i++) this.push(i===35?undefined:i);
}});
let count=0;
const consumer=new Writable({objectMode:true,highWaterMark:1,write(value,enc,done){
    check(value===(count===35?undefined:count),"queue ordering");
    if (++count===80) finish();
    done();
}});
const complete=finished(consumer);
source.pipe(split).pipe(consumer);
await complete;
check(count===80 && !split.readableLength,"pipe streaming");

const path="/sd/transform.tmp";
await fs.writeFile(path,"old");
for (const abort of [false,true]) {
    const ctl=new AbortController();
    const problem=Error("stopped");
    const transform=new Transform({signal:ctl.signal,transform(value,enc,done) {
        this.push("new");
        setTimeout(()=>abort ? ctl.abort(problem) : done(problem),10);
    }});
    const dest=createWriteStream(path,{highWaterMark:1});
    const err=await pipeline(["start"],transform,dest).catch(e=>e);
    check(abort ? err?.cause===problem : err===problem,"transform failure");
    check(transform.destroyed && dest.closed && !transform.listenerCount("error") &&
          !transform.listenerCount("close") && await fs.readFile(path,"utf8")==="old","rollback");
}
await fs.unlink(path);
{
    const written=[],received=[];
    let done=false;
    const d=new Duplex({objectMode:true,highWaterMark:1,
        read() { this.push("reply"); this.push(null); },
        write(value,enc,cb) { written.push(value); setTimeout(cb,1); }
    });
    check(d instanceof Readable && d instanceof Writable && new PassThrough() instanceof Duplex,"brands");
    const both=finished(d).then(()=>{done=true;});
    const read=finished(d,{writable:false});
    d.on("data",value=>received.push(value));
    await read;
    check(!done && d.writable && !d.readable && !d.closed && received.join()==="reply","half open");
    check(!d.write(42) && d.writableNeedDrain,"duplex pressure");
    await once(d,"drain");
    d.end(7);
    await both;
    check(done && written.join()==="42,7" && d.writableFinished,"duplex finish");
}
{
    for (const keep of [false,true]) {
        const duplex=new Duplex({read(){this.push("read");this.push(null);},write(b,e,cb){cb();}});
        for await (const chunk of (keep ? duplex.iterator({destroyOnReturn:false}) : duplex))
            check(chunk.toString()==="read","iterator data");
        check(duplex.writable===keep,"iterator ownership");
        if (keep) duplex.end();
    }
}
{
    const late=new Duplex({read(){},write(chunk,enc,cb){cb();}});
    const closed=finished(late);
    const sent=finished(late,{readable:false});
    late.end("sent");
    await sent;
    check(!late.closed && late.readable && !late.writable,"write half");
    const reply=[];
    late.on("data",chunk=>reply.push(chunk.toString()));
    late.push("late"); late.push(null);
    await closed;
    check(reply.join()==="late","reply after finish");
}
{
    const order=[];
    const d=new Duplex({
        allowHalfOpen:false,
        read(){ this.push(null); },
        write(b,enc,cb){ order.push(b.toString()); cb(); },
        final(cb){ order.push("final"); cb(); },
        destroy(err,cb){ order.push("destroy"); setTimeout(()=>cb(err),1); }
    });
    const closed=once(d,"close");
    d.on("end",()=>{order.push("end");d.write("last");});
    d.on("finish",()=>order.push("finish"));
    d.resume();
    await closed;
    check(order.join()==="end,last,final,finish,destroy","auto-close "+order);
}
{
    const ctl=new AbortController();
    const d=new Duplex({signal:ctl.signal,read(){this.push(null);},write(b,enc,cb){cb();}});
    const done=finished(d).catch(e=>e);
    d.resume();
    await finished(d,{writable:false});
    ctl.abort("stop");
    const err=await done;
    check(err?.code==="ABORT_ERR" && err.cause==="stop" && d.destroyed &&
          !getEventListeners(ctl.signal,"abort").length,"abort after EOF");
}
{
    const duplex=new Duplex({read(){},write(b,enc,cb){ this.push(b); cb(); },
                             final(cb){ this.push(null); cb(); }});
    await pipeline(Readable.from(["left","right"]),duplex,createWriteStream(path));
    check(await fs.readFile(path,"utf8")==="leftright","duplex pipeline");
    await fs.unlink(path);
}
console.log("duplex-ok");
console.log("transform-ok");
