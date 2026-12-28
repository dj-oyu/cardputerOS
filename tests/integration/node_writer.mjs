import fs,{WriteStream,createWriteStream,promises as p} from "node:fs";
import {finished,pipeline} from "node:stream/promises";
import {once} from "node:events";
import {tmpdir} from "node:os";
import {join} from "node:path";
const dir=await p.mkdtemp(join(tmpdir(),"writer-"));
const file=join(dir,"file");
const device=process.platform==="cardputeros";
function check(ok,key) { if (!ok) throw Error("writer "+key); }
try {
    const source=new WriteStream(file,{flags:"wx"});
    check(source instanceof fs.WriteStream && source.pending,"pending");
    const events=[];
    for (const name of ["open","ready","finish","close"]) source.on(name,()=>events.push(name));
    source.end("abcdef");
    await finished(source);
    check(source.bytesWritten===6 && events.join()==="open,ready,finish,close","lifecycle "+events);
    const handle=await p.open(file,"r+");
    const first=handle.createWriteStream({start:2,autoClose:false,flush:true});
    check(!first.pending && first.fd===handle.fd && !first.autoClose,"handle");
    first.cork();
    first.write("X");
    first.end("Y");
    await finished(first);
    check(first.bytesWritten===2 && !first.closed,"retain");
    if (device) check(await p.readFile(file,"utf8")==="abcdef","still private");
    await handle.write("!");
    const retainedClosed=once(first,"close");
    first.destroy();
    await retainedClosed;
    await handle.close();
    check(await p.readFile(file,"utf8")==="!bXYef","cursor");
    const fd=fs.openSync(file,"r+");
    const second=createWriteStream(null,{fd,start:1});
    await pipeline(["A","B"],second);
    check(second.closed && second.bytesWritten===2 && await p.readFile(file,"utf8")==="!ABYef","fd");
    const third=createWriteStream(file,{flags:"a",autoClose:false});
    const closed=once(third,"close");
    third.write("Z");
    third.close();
    await closed;
    check(await p.readFile(file,"utf8")==="!ABYefZ","explicit close");
    if (device) {
        for (const autoClose of [true,false]) {
            const h=await p.open(file,"w+");
            const controller=new AbortController();
            const writer=h.createWriteStream({autoClose,signal:controller.signal,highWaterMark:1});
            check((await h.close().catch(e=>e.code))==="EBUSY","active close");
            let code;
            try { fs.closeSync(h.fd); } catch(e) { code=e.code; }
            check(code==="EBUSY","active sync close");
            const aborted=finished(writer).catch(e=>e);
            writer.write(Buffer.alloc(32769,65));
            await once(writer,"drain");
            controller.abort("stop");
            check((await aborted).code==="ABORT_ERR","abort");
            await h.close();
            check(await p.readFile(file,"utf8")==="!ABYefZ","rollback");
        }
        const sink=createWriteStream(file);
        await once(sink,"ready");
        const stopped=once(sink,"close");
        sink.write("partial");
        sink.destroy();
        await stopped;
        check(await p.readFile(file,"utf8")==="!ABYefZ","silent discard");
    }
} finally { await p.rm(dir,{recursive:true}); }
console.log("writer-ok");
