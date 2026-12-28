import {createReadStream,createWriteStream,ReadStream,truncate,copyFile,promises as fs} from "node:fs";
import {pipeline} from "node:stream/promises";
import {createHash} from "node:crypto";
import {once} from "node:events";
function check(ok,label) { if (!ok) throw Error(label); }
const src = "/sd/scripts/input.bin", dst = "/sd/output.bin";
{
    const path="/sd/encoded.txt";
    await fs.writeFile(path,"41","hex");
    await fs.appendFile(path,"Qg==",{encoding:"base64"});
    check(await fs.readFile(path,"base64url")==="QUI","encoded append");
    const file = await fs.open(path,"r+");
    const wrote = await file.write("00ff",0,"hex");
    check(wrote.bytesWritten===2 && await file.readFile("hex")==="00ff","handle encoding");
    await file.close();
    const output=createWriteStream(path,{encoding:"hex"});
    const done=once(output,"finish");
    output.write("41");
    output.setDefaultEncoding("base64").write("Qg==");
    output.end("43","hex");
    await done;
    check(await fs.readFile(path,"hex")==="414243","writable encoding");
    const bytes=Buffer.from("01fffe02","hex");
    async function* parts() {
        yield "0041";
        check(await fs.readFile(path,"utf8")==="ABC","invisible partial write");
        yield new DataView(bytes.buffer,bytes.byteOffset+1,2);
        yield "e697a5";
    }
    await fs.writeFile(path,parts(),"hex");
    check(await fs.readFile(path,"hex")==="0041fffee697a5","mixed chunks");
    const ctrl = new AbortController();
    async function* interrupted() {
        yield Buffer.alloc(17000);
        ctrl.abort("cancelled");
    }
    const error=await fs.appendFile(path,interrupted(),{signal:ctrl.signal}).catch(e=>e);
    check(error?.code==="ABORT_ERR" && error.cause==="cancelled","abort on final next");
    async function* faulty() { yield "oops"; throw Error("source failed"); }
    check((await fs.writeFile(path,faulty()).catch(e=>e)).message==="source failed","iterator error");
    check(await fs.readFile(path,"hex")==="0041fffee697a5","iterable rollback");
    check((await fs.readFile(path,{signal:ctrl.signal}).catch(e=>e)).code==="ABORT_ERR","read abort");
    check((await fs.writeFile(path,"bad","bogus").catch(e=>e)).code==="ERR_INVALID_ARG_VALUE","invalid encoding");
    await fs.writeFile(path,["日","本","🙂"],"utf16le");
    check(await fs.readFile(path,"ucs2")==="日本🙂","utf16le");
    await fs.writeFile(path,[Buffer.alloc(65535,65),"🙂"]);
    const textFile=await fs.open(path);
    const text=await textFile.readFile("utf8");
    await textFile.close();
    check(text.length===65537 && text.endsWith("🙂"),"handle boundary");
    const base=await fs.readFile(path,"base64");
    check(base===Buffer.from(text).toString("base64"),"base64 boundary");
    await fs.unlink(path);
    console.log("file-codecs-ok");
}
const source = createReadStream(src);
check(source.pending && source instanceof ReadStream,"pending");
const events = [];
for (const name of ["open","ready","end","close"]) source.on(name,()=>events.push(name));
await pipeline(source,createWriteStream(dst));
check(source.closed && source.bytesRead === 3145731 && events.join()==="open,ready,end,close","lifecycle "+events);
async function verifyCopy(label) {
    const hash = createHash("sha256");
    for await (const part of createReadStream(dst,{highWaterMark:32768})) {
        check(Buffer.isBuffer(part) && part.length<=32768,"block");
        hash.update(part);
    }
    check(hash.digest("hex")==="EXPECTED_HASH",label);
}
await verifyCopy("stream copy");
{
    const {PassThrough}=await import("node:stream");
    const {finished}=await import("node:stream/promises");
    const sink=createWriteStream(dst,{highWaterMark:1});
    const done=finished(sink);
    createReadStream(src,{highWaterMark:16384}).pipe(new PassThrough({highWaterMark:1})).pipe(sink);
    await done;
    await verifyCopy("pipe large file");
    console.log("pipe-copy-ok");
}
console.log("copy-ok",source.bytesRead);
await fs.writeFile(dst,"old");
const {COPYFILE_EXCL,COPYFILE_FICLONE,COPYFILE_FICLONE_FORCE}=fs.constants;
for (const [file,mode,code] of [[src,COPYFILE_EXCL,"EEXIST"],[src,COPYFILE_FICLONE_FORCE,"ENOTSUP"],
                               [src,8,"ERR_OUT_OF_RANGE"],["/sd/no-source",0,"ENOENT"]]) {
    const err=await fs.copyFile(file,dst,mode).catch(e=>e);
    check(err?.code===code && await fs.readFile(dst,"utf8")==="old","copy error "+code);
    if (code==="ENOENT") check(err.path===file && err.dest===dst && err.syscall==="copyfile","copy metadata");
}
let tick=false;
const copying=fs.copyFile(src,dst,COPYFILE_FICLONE);
setTimeout(()=>{tick=true;},0);
await copying;
check(tick,"async copy");
await verifyCopy("native copy");
console.log("copyfile-ok",source.bytesRead);
const range = createReadStream(dst,{start:65534,end:65537,highWaterMark:2});
const pieces = [];
for await (const part of range) pieces.push(part);
check(pieces.length===2 && pieces[0][0]===254 && pieces[1][1]===1 && range.bytesRead===4,"range");
for await (const unexpected of createReadStream(src,{start:4000000})) throw Error("past EOF");
// The snapshot must stay on SD even when the file exceeds the VM budget.
const large = await fs.open(dst,"r+");
await large.write("END",3145728);
const tail = await large.read({position:3145728,length:3});
check(tail.buffer.subarray(0,3).toString()==="END","large update");
await large.close();
await fs.writeFile(dst,Buffer.from("e28241eda080","hex"));
check(await fs.readFile(dst,"utf8")==="\ufffdA\ufffd\ufffd\ufffd","lossy read");
await fs.writeFile(dst,"日本🙂");
const ram="/tmp/copy-test.txt";
await new Promise((resolve,reject)=>copyFile(dst,ram,COPYFILE_EXCL,err=>err?reject(err):resolve()));
check(await fs.readFile(ram,"utf8")==="日本🙂","cross-mount copy");
await fs.copyFile(ram,dst);
await fs.unlink(ram);
const text = createReadStream(dst,{encoding:"utf8",highWaterMark:1});
let out = "";
const closed = once(text,"close");
text.on("data",chunk=>{
    out += chunk;
    text.pause();
    setImmediate(()=>text.resume());
});
await closed;
check(out==="日本🙂" && text.bytesRead===10,"text");
for (const enc of ["base64","base64url","hex"]) {
    let result="";
    for await (const part of createReadStream(dst,{highWaterMark:1}).setEncoding(enc)) result+=part;
    check(result===Buffer.from("日本🙂").toString(enc),"file decoder "+enc);
}
const tails = [];
for (let i=0;i<36;i++) {
    for await (const part of createReadStream(dst)) tails.push(part);
}
check(tails.length===36 && tails.every(b=>b.toString()==="日本🙂"),"retained tails");
for (let i=0;i<12;i++) {
    const early = createReadStream(src,{highWaterMark:17});
    for await (const chunk of early) break;
    check(early.closed && early.bytesRead===17,"break cleanup");
}
const ctrl = new AbortController();
const aborted = createReadStream(src,{signal:ctrl.signal,highWaterMark:4096});
async function* stop(chunks) {
    for await (const chunk of chunks) {
        yield chunk;
        ctrl.abort("stop");
    }
}
const error = await pipeline(aborted,stop,createWriteStream(dst)).catch(e=>e);
check(error?.code==="ABORT_ERR" && aborted.closed,"abort");
const missing = await pipeline(createReadStream("/sd/no-input"),createWriteStream(dst)).catch(e=>e);
check(missing?.code==="ENOENT" && await fs.readFile(dst,"utf8")==="日本🙂","rollback");
const handle = await fs.open(src);
const view = Buffer.alloc(8).subarray(2,6);
const first = await handle.read(view,1,2,null);
check(first.buffer===view && first.bytesRead===2 && view[2]===1,"sequential");
const last = await handle.read({position:3145728,length:8});
check(last.bytesRead===3 && last.buffer.subarray(0,3).toString()==="end","position");
const targets = [Buffer.alloc(65537),new DataView(new ArrayBuffer(3)),Buffer.alloc(0)];
const vector = await handle.readv(targets,42);
check(vector.buffers===targets && vector.bytesRead===65540 && targets[0][65536]===42 &&
      targets[1].getUint8(2)===45,"vector cursor");
const short = [Buffer.alloc(2),Buffer.alloc(2)];
check((await handle.readv(short,3145728)).bytesRead===3 && short[0].toString()==="en" &&
      short[1][0]===100 && short[1][1]===0,"short vector");
check((await handle.read(view,{position:4000000})).bytesRead===0,"handle eof");
const next = handle.read(view);
const closing = handle.close();
check((await next).bytesRead===4 && view[0]===2 && view[3]===5,"saved cursor");
await closing;
check(handle.fd===-1 && (await handle.read().catch(e=>e.code))==="EBADF","closed handle");
const writeHandle = await fs.open(dst,"w");
const header = await writeHandle.write("abc");
check(header.bytesWritten===3 && await fs.readFile(dst,"utf8")==="日本🙂","private stage");
const pendingWrite = writeHandle.write(view,1,2);
const pendingTail = fs.writeFile(writeHandle,"tail");
let closes=0;
writeHandle.on("close",()=>closes++);
await Promise.all([pendingWrite,pendingTail,writeHandle.close(),writeHandle.close()]);
const saved = await fs.open(dst);
const prefix = await saved.read({length:5});
check(closes===1 && prefix.buffer[3]===3 && prefix.buffer[4]===4 &&
      await fs.readFile(saved,"utf8")==="tail","commit and cursor");
await saved.close();
const failed = await fs.open(dst,"w");
await failed.writeFile("must not publish");
check(await failed.write(view,0,2,0xffffffff).catch(e=>e.code)==="EFBIG","file too large");
check(await failed.close().catch(e=>e.code)==="EFBIG" &&
      (await fs.readFile(dst,"utf8")).endsWith("tail"),"failed transaction");
const positioned = await fs.open(dst,"w");
await positioned.write("aaa");
await positioned.write("b",1);
const parts = [Buffer.from("x"), Buffer.alloc(0), new Uint8Array([121])];
const vectorWrite = await positioned.writev(parts,1);
check(vectorWrite.buffers===parts && vectorWrite.bytesWritten===2,"writev result");
const payload = Buffer.alloc(32769);
payload[0]=42; payload[16384]=43; payload[32768]=44;
await positioned.write(payload,{position:8193});
await positioned.write("z");
check((await fs.readFile(dst,"utf8")).endsWith("tail"),"positioned visibility");
await positioned.close();
const patched = await fs.readFile(dst);
check(patched.length===40962 && patched.subarray(0,4).toString()==="axyz" &&
      patched.subarray(4,8193).every(v=>v===0) && patched[8193]===42 &&
      patched[24577]===43 && patched[40961]===44,"gap and multiblock position");
await fs.writeFile(dst,"before");
const a = await fs.open(dst,"a"), b = await fs.open(dst,"a");
await a.write("ta",0);
await fs.appendFile(a,"il");
await b.appendFile("B");
check(await fs.readFile(dst,"utf8")==="before","unpublished appends");
await b.close();
await fs.appendFile(dst,"+");
await a.close();
check(await fs.readFile(dst,"utf8")==="beforeB+tail","append close order");
const fresh = await fs.open("/sd/new-append.txt","a");
await fresh.write(Buffer.from("ok"));
await fresh.close();
check(await fs.readFile("/sd/new-append.txt","utf8")==="ok","new append");
console.log("position-append-ok");
const appendPath = "/sd/append-view.txt";
const exclusive = await fs.open(appendPath,"ax+");
check((await exclusive.read()).bytesRead===0,"new append view");
check(await fs.open(appendPath,"wx").catch(e=>e.code)==="EEXIST","exclusive reservation");
await exclusive.write("abc");
await exclusive.close();
check(await fs.open(appendPath,"xa").catch(e=>e.code)==="EEXIST","exclusive existing");
const left = await fs.open(appendPath,"a+");
const {O_CREAT,O_RDWR,O_APPEND} = fs.constants;
const right = await fs.open(appendPath,O_APPEND|O_CREAT|O_RDWR);
check((await left.read(Buffer.alloc(1))).buffer[0]===97,"append initial position");
await left.write("!",0);
check(await left.readFile("utf8")==="bc!","positioned append preserves read cursor");
await right.write("R");
check(await right.readFile("utf8")==="","sequential append advances cursor");
await right.close();
check(await fs.readFile(appendPath,"utf8")==="abcR","append publication");
const ownView = await left.read({length:8,position:0});
check(ownView.bytesRead===4 && ownView.buffer.subarray(0,4).toString()==="abc!","append snapshot");
await left.write("L");
await left.close();
check(await fs.readFile(appendPath,"utf8")==="abcR!L","append suffix merge");
const untouched = await fs.open(appendPath,"a+");
await fs.unlink(appendPath);
await untouched.close();
check(await fs.access(appendPath).catch(e=>e.code)==="ENOENT","unchanged append recreated file");
const raced = await fs.open(appendPath,"wx+");
await raced.write("loser");
await fs.writeFile(appendPath,"first");
check(await raced.close().catch(e=>e.code)==="EEXIST" &&
      await fs.readFile(appendPath,"utf8")==="first","exclusive recheck");
console.log("append-view-ok");
const editPath = "/sd/edit.txt";
check(await fs.open(editPath,"r+").catch(e=>e.code)==="ENOENT","r+ requires existing file");
await fs.writeFile(editPath,"abcdef");
const edit = await fs.open(editPath,"r+");
const head = await edit.read({length:2});
check(head.buffer.subarray(0,2).toString()==="ab","r+ starts at zero");
await edit.write("XY");
await edit.datasync();
check(await fs.readFile(editPath,"utf8")==="abcdef","datasync kept edit private");
check(await edit.readFile("utf8")==="ef","shared cursor");
const own = await edit.read({position:0,length:6});
check(own.buffer.subarray(0,6).toString()==="abXYef","read own writes");
await edit.close();
const clean = await fs.open(editPath,"r+");
check(await clean.readFile("utf8")==="abXYef","r+ commit");
await fs.writeFile(editPath,"later");
await clean.close();
check(await fs.readFile(editPath,"utf8")==="later","clean r+ clobbered replacement");
const duplex = await fs.open(editPath,"w+");
check((await duplex.read()).bytesRead===0,"w+ empty");
await duplex.write("private",0);
await duplex.sync();
check(await duplex.readFile("utf8")==="private" &&
      await fs.readFile(editPath,"utf8")==="later","w+ isolated");
await duplex.close();
check(await fs.readFile(editPath,"utf8")==="private","w+ commit");
const rollback = await fs.open(editPath,"r+");
await rollback.write("broken");
await rollback.sync();
// VM shutdown must discard even a synced edit.
console.log("update-ok");
const resizePath = "/sd/resize.txt";
check(await fs.truncate(resizePath).catch(e=>e.code)==="ENOENT","truncate missing");
await fs.writeFile(resizePath,"abcdef");
const resized = await fs.open(resizePath,"r+");
await resized.read({length:5});
await resized.truncate(2);
check((await resized.read()).bytesRead===0,"cursor past EOF");
await resized.write("Z");
const restored = await resized.read({position:0,length:8});
check(restored.bytesRead===6 && restored.buffer.subarray(0,6).join()==="97,98,0,0,0,90",
      "truncate preserved cursor and cleared old bytes");
await resized.truncate(1);
await resized.truncate(8200);
await resized.write("Q",6);
check((await resized.read({length:1})).buffer[0]===81,"cursor after regrow");
check(await fs.readFile(resizePath,"utf8")==="abcdef","resize visibility");
await resized.close();
const grown = await fs.readFile(resizePath);
check(grown.length===8200 && grown[0]===97 && grown[6]===81 &&
      grown.subarray(7).every(x=>x===0),"zero filled growth");
await fs.truncate(resizePath,1);
await fs.truncate(resizePath,4097);
const extended = await fs.readFile(resizePath);
check(extended.length===4097 && extended[0]===97 &&
      extended.subarray(1).every(v=>v===0),"path growth");
await fs.truncate(resizePath,1);
const resizeAppend = await fs.open(resizePath,"a");
await resizeAppend.write("xyz");
await resizeAppend.truncate(3);
await resizeAppend.write("!");
await resizeAppend.close();
check(await fs.readFile(resizePath,"utf8")==="axy!","truncate staged suffix");
const resizeView = await fs.open(resizePath,"a+");
await resizeView.truncate(2);
await resizeView.write("z",0);
check(await resizeView.readFile("utf8")==="axz","truncate append view");
await resizeView.close();
const invalidResize = await fs.open(resizePath,"r+");
await invalidResize.truncate();
check(await invalidResize.truncate(2**32).catch(e=>e.code)==="EFBIG" &&
      await invalidResize.close().catch(e=>e.code)==="EFBIG" &&
      await fs.readFile(resizePath,"utf8")==="axz","rollback invalid truncate");
await new Promise((resolve,reject)=>truncate(resizePath,-1,err=>err?reject(err):resolve()));
check((await fs.stat(resizePath)).size===0,"callback truncate");
console.log("truncate-ok");
const abandoned = await fs.open(dst,"w");
const big = await abandoned.write(Buffer.alloc(32769));
check(big.bytesWritten===32769,"multiple stage writes");
// Leave this handle open. The next VM checks the previous committed value.
console.log("handles-ok");
console.log("reader-ok");
