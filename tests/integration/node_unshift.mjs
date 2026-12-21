import {Readable,PassThrough} from "node:stream";
import {finished} from "node:stream/promises";
function check(ok,why) { if (!ok) throw Error("unshift "+why); }
{
    const data=Buffer.from("header\r\nbody");
    const s=new Readable({read(){},highWaterMark:4});
    s.push(data);
    const read=s.read();
    check(!s.unshift(read.subarray(8)) && s.readableLength===4,"pressure");
    const tail=s.read(4);
    check(tail.buffer===data.buffer && tail.toString()==="body","borrowed slice");
    s.push("cd");
    s.push(null);
    check(!s.unshift("62","hex") && !s.unshift(Uint8Array.of(97)),"eof");
    check(s.read(3).toString()==="abc" && s.read(2).toString()==="d","span");
    await finished(s);
}
{
    const s=new Readable({objectMode:true,read(){}});
    s.push(100);
    for (let n=99;n>=0;n--) s.unshift(n);
    s.unshift(undefined);
    s.push(101);
    check(s.readableLength===103 && s.read()===undefined,"undefined");
    for (let n=0;n<102;n++) check(s.read()===n,"queue "+n);
    for (let n=0;n<96;n++) s.unshift(n);
    for (let n=95;n>=0;n--) check(s.read()===n,"recycle "+n);
    s.push(null);
    s.read();
    await finished(s);
}
{
    const s=new Readable({read(){}}).setEncoding("utf8");
    const word=Buffer.from("日本");
    s.push(word.subarray(0,4));
    check(s.read()==="日","decoder prefix");
    s.unshift("e69db1","hex");
    s.push(word.subarray(4));
    s.push(null);
    check(s.read(2)==="東本","decoder suffix");
    s.read();
    await finished(s);
}
{
    let calls=0;
    const s=new Readable({read(){calls++;}});
    check(s.read(3)===null && s.unshift("a"),"wait");
    check(s.read(3)===null && calls===1,"single read");
    s.push("bc");
    s.push(null);
    check(s.read(3).toString()==="abc","pending");
    s.read();
    await finished(s);
}
{
    const source=Readable.from([2,4]);
    source.unshift(1);
    const values=[];
    for await (const n of source) {
        values.push(n);
        if (n===2) source.unshift(3);
    }
    check(values.join()==="1,2,3,4","iterator");
    const pass=new PassThrough();
    pass.unshift("a");
    pass.end("b");
    let text="";
    for await (const c of pass) text+=c;
    check(text==="ab","transform");
}
{
    const s=new Readable({read(){this.push(null);},autoDestroy:false});
    const ended=finished(s);
    s.resume();
    await ended;
    const error=new Promise(resolve=>s.once("error",resolve));
    check(!s.unshift("x") && (await error).code==="ERR_STREAM_UNSHIFT_AFTER_END_EVENT","after end");
}
if (process.platform==="cardputeros") {
    let calls=0;
    const s=new Readable({read(){calls++;}});
    const it=s[Symbol.asyncIterator]();
    const request=it.next();
    await new Promise(resolve=>setImmediate(resolve));
    s.unshift("a");
    check((await request).value.toString()==="a","wake");
    const next=it.next();
    await new Promise(resolve=>setImmediate(resolve));
    check(calls===1,"async outstanding");
    s.push("b");
    s.push(null);
    check((await next).value.toString()==="b" && (await it.next()).done,"async tail");
}
console.log("unshift-ok");
