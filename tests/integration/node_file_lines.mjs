import {open,writeFile,unlink,mkdtemp,rmdir} from "node:fs/promises";
import {once} from "node:events";
import {tmpdir} from "node:os";
import {join} from "node:path";
const device=process.platform==="cardputeros";
const check=(ok,label)=>{ if (!ok) throw Error("file lines "+label); };
const root=await mkdtemp(join(tmpdir(),"lines-")), path=join(root,"utf8");
try {
    await writeFile(path,"@春\r\n😀\r\n\n終!");
    const f=await open(path);
    const prefix=Buffer.alloc(1);
    await f.read(prefix,0,1,null);
    const lines=f.readLines({start:1,end:15,highWaterMark:1,autoClose:false});
    const seen=[];
    for await (const line of lines) seen.push(line);
    check(seen.join("|")==="春|😀||終","CRLF and UTF8 "+seen.join("|"));
    check(f.fd>=0 && await f.readFile("utf8")==="春\r\n😀\r\n\n終!","position");
    await f.close();
    const g=await open(path);
    const closed=once(g,"close");
    const events=[];
    const reader=g.readLines({highWaterMark:2});
    reader.on("line",line=>events.push(line));
    await closed;
    check(g.fd===-1 && events.join("|")==="@春|😀||終!","line events");
    if (device) {
        const big="/sd/scripts/lines-large.txt";
        for (let i=0;i<10;i++) {
            const h=await open(big);
            const done=once(h,"close");
            for await (const text of h.readLines({highWaterMark:4096})) {
                check(text.length===1023,"first");
                break;
            }
            await done;
        }
        const h=await open(big);
        for (let i=0;i<12;i++) {
            for await (const text of h.readLines({start:0,highWaterMark:4096,autoClose:false})) break;
            check(h.fd>=0 && !h.listenerCount("close"),"detached stream");
        }
        const ctrl=new AbortController();
        const cancelled=h.readLines({signal:ctrl.signal})[Symbol.asyncIterator]();
        const waiting=cancelled.next().catch(e=>e);
        ctrl.abort();
        check((await waiting).name==="AbortError","abort");
        await h.close();
        const stream=await open(big);
        const done=once(stream,"close");
        let n=0;
        for await (const text of stream.readLines({highWaterMark:8192})) {
            check(text.length===1023 && text[0]==="x","large line");
            if (++n%512===0) await new Promise(resolve=>setImmediate(resolve));
        }
        await done;
        check(n===2304,"line count "+n);
    }
} finally {
    await unlink(path);
    await rmdir(root);
}
console.log("file-lines-ok");
