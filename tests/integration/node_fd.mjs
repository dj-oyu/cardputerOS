import fs,{open,close,read,write,readv,writev,fsync,fdatasync,ftruncate} from "node:fs";
import {promisify} from "node:util";
import {once} from "node:events";
import {tmpdir} from "node:os";
import {join} from "node:path";

function check(ok,key) { if (!ok) throw Error("fd "+key); }
const p=fs.promises;
const dir=await p.mkdtemp(join(tmpdir(),"fd-"));
const path=join(dir,"file");
const acquire=promisify(open),release=promisify(close);
const get=promisify(read),put=promisify(write);
const device=process.platform==="cardputeros";
try {
    check(fs.read===read && fs.writev===writev,"exports");
    await p.writeFile(path,"before");
    let fd=await acquire(path,"w+");
    check(Number.isInteger(fd) && fd>=3,"number");
    const first=await put(fd,"東京",null,"utf8");
    check(first.bytesWritten===6 && first.buffer==="東京","string");
    const bytes=Buffer.from("!AB!");
    const out=await put(fd,bytes,{offset:1,length:2});
    check(out.bytesWritten===2 && out.buffer===bytes,"view");
    const more=[Buffer.from("C"),Uint8Array.of(68,69)];
    const result=await promisify(writev)(fd,more);
    check(result.bytesWritten===3 && result.buffer===more,"writev");
    await promisify(ftruncate)(fd,10);
    await promisify(fsync)(fd);
    await promisify(fdatasync)(fd);
    const dest=Buffer.alloc(9,42);
    const part=await get(fd,dest,1,6,0);
    check(part.buffer===dest && part.bytesRead===6 && dest.toString("utf8",1,7)==="東京" &&
          dest[0]===42 && dest[7]===42,"read range");
    const pair=[Buffer.alloc(2),Buffer.alloc(4)];
    const vec=await promisify(readv)(fd,pair,6);
    check(vec.buffers===pair && vec.bytesRead===4 && pair[0].toString()==="AB" &&
        pair[1].toString("ascii",0,2)==="CD","readv eof");
    if (device) check(await p.readFile(path,"utf8")==="before","sync keeps staged");
    await release(fd);
    check(await p.readFile(path,"utf8")==="東京ABCD","published");
    const old=fd;
    fd=await acquire(path);
    if (device) {
        check(old!==fd && await get(old).catch(e=>e.code)==="EBADF","stale descriptor");
    }
    const one=await get(fd,{length:6});
    check(one.bytesRead===6 && one.buffer.toString("utf8",0,6)==="東京","auto buffer");
    const tail=await promisify(fs.readFile)(fd,"utf8");
    check(tail==="ABCD","readFile position");
    await release(fd);
    check(await release(fd).catch(e=>e.code)==="EBADF","double close");
    const handle=await p.open(path,"a");
    const id=handle.fd;
    await promisify(fs.appendFile)(id,"!");
    if (device) await release(id);
    else await handle.close();
    if (device) check(handle.fd===-1,"callback closes promise handle");
    check(await p.readFile(path,"utf8")==="東京ABCD!","append");
    const reader=fs.createReadStream(path,{highWaterMark:1});
    const [streamFd]=await once(reader,"open");
    check(reader.fd===streamFd && streamFd>=3,"stream open");
    const prefix=await get(streamFd,{position:0,length:3});
    check(prefix.buffer.toString("utf8",0,prefix.bytesRead)==="東","stream fd read");
    const closedStream=once(reader,"close");
    reader.destroy();
    await closedStream;
    check(reader.fd===null && await get(streamFd).catch(e=>e.code)==="EBADF","stream close");
    const shared=await p.open(path);
    const range=shared.createReadStream({start:3,end:6,highWaterMark:1,encoding:"utf8",autoClose:false});
    check(!range.pending && range.fd===shared.fd && !range.autoClose,"attached");
    check((await range.toArray()).join("")==="京A" && range.bytesRead===4 && !range.closed,"range");
    const cursor=fs.createReadStream(null,{fd:shared.fd,end:5,autoClose:false});
    check(Buffer.concat(await cursor.toArray()).toString()==="東京","position preserved");
    check(await shared.readFile("utf8")==="ABCD!","position advanced");
    const finishedRange=once(range,"close");
    await shared.close();
    await finishedRange;
    const owned=await p.open(path);
    const bound=fs.createReadStream("ignored",{fd:owned,highWaterMark:1});
    const boundClosed=new Promise(resolve=>bound.once("close",resolve));
    for await (const chunk of bound) break;
    await boundClosed;
    check(owned.fd===-1,"auto close");
    const staging=await p.open(path,"r+");
    await staging.write("X",6);
    const preview=staging.createReadStream({start:6,end:7,autoClose:false});
    check(Buffer.concat(await preview.toArray()).toString()==="XB","stage preview");
    if (device) check(await p.readFile(path,"utf8")==="東京ABCD!","preview private");
    await staging.write("A",6);
    await staging.close();
    if (device) {
        fd=await acquire(path,"w");
        const pending=put(fd,"partial");
        const failed=get(fd).catch(e=>e.code);
        const closed=release(fd).catch(e=>e.code);
        check((await pending).bytesWritten===7 && await failed==="EBADF" &&
              await closed==="EBADF","queued failure");
        check(await p.readFile(path,"utf8")==="東京ABCD!","rollback");
        fd=await acquire(path,"w");
        const a=promisify(fs.writeFile)(fd,"A");
        const b=put(fd,"B");
        await release(fd);
        await Promise.all([a,b]);
        check(await p.readFile(path,"utf8")==="AB","close waits");
    }
} finally { await p.rm(dir,{recursive:true}); }
console.log("fd-ok");
