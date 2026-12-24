import {Buffer as B} from "node:buffer";
import {memoryUsage} from "node:process";
{
    const before = memoryUsage();
    const bytes = B.alloc(65536);
    const view = bytes.subarray(3);
    const after = memoryUsage();
    if (view.length !== 65533 || memoryUsage !== process.memoryUsage ||
        after.arrayBuffers !== before.arrayBuffers + bytes.length ||
        after.external !== after.arrayBuffers || after.heapUsed <= 0 ||
        after.heapTotal + after.external !== after.rss || after.peakRss < after.rss ||
        after.memoryLimit < after.peakRss || memoryUsage.rss() <= 0)
        throw Error("memory usage " + JSON.stringify([before, after]));
}
{
    function userFn() { return 1234; }
    class UserClass { test() { return 5678; } }
    if (!userFn.toString().includes("return 1234") || !UserClass.toString().includes("return 5678"))
        throw Error("function source");
    if (!B.prototype.write.toString().includes("[native code]")) throw Error("runtime source");
}
import z from "node:zlib";
import {createGunzip} from "zlib";
import bare from "buffer";
import EventEmitter, {once, on, getEventListeners, errorMonitor, setMaxListeners} from "events";
import os from "node:os";
import {pathToFileURL,fileURLToPath} from "url";
import fs from "fs/promises";
import {promises} from "node:fs";
import {createWriteStream,readFile} from "fs";
import {setImmediate as immediate, setInterval as ticks, setTimeout as sleep, scheduler} from "node:timers/promises";
import {Readable, Transform, PassThrough, Writable, addAbortSignal, finished as observe} from "stream";
import {pipeline,finished} from "node:stream/promises";
import path from "node:path";
import posix from "path/posix";
import {format, formatWithOptions, inspect, promisify, callbackify} from "util";
import {createHash,createHmac,timingSafeEqual,randomBytes} from "node:crypto";
function check(ok, label) { if (!ok) throw Error(label); }
{
    let code, count = 0;
    try { process.nextTick(null); } catch(e) { code = e.code; }
    check(code === "ERR_INVALID_ARG_TYPE", "tick type");
    const rejected = Promise.reject(Error("handled by a tick"));
    process.nextTick(()=>rejected.catch(()=>{}));
    for (let i=0;i<96;i++) process.nextTick((n,a,b,c,d)=>{
        check(count++ === n && a+b+c+d === 10, "tick fifo");
    }, i,1,2,3,4);
    await new Promise(resolve => process.nextTick(resolve));
    check(count === 96, "tick drain");
}
{
    const target = new EventTarget(), calls = [];
    const late = () => calls.push("late");
    const handler = {handleEvent(e) {
        check(this === handler && e.currentTarget === target, "receiver");
        calls.push(e.detail);
        target.removeEventListener("x", late);
        target.dispatchEvent(new Event("x"));
        e.preventDefault();
    }};
    target.addEventListener("x", handler, {once:true});
    target.addEventListener("x", late);
    const event = new CustomEvent("x", {detail:42, cancelable:true});
    check(!target.dispatchEvent(event) && calls.join() === "42" && !event.currentTarget, "dispatch");
    const controller = new AbortController();
    controller.signal.addEventListener("abort", () => { throw Error("isolated"); });
    controller.signal.onabort = e => calls.push(e.target.reason);
    controller.abort("cancel");
    controller.abort("again");
    check(calls.join() === "42,cancel" && AbortSignal.abort().reason.name === "AbortError", "abort");
    const timeout = AbortSignal.timeout(5);
    await new Promise(resolve => { timeout.onabort = resolve; });
    check(timeout.reason.name === "TimeoutError", "timeout event");
}
{
    const a = new AbortController(), b = new AbortController();
    const combined = AbortSignal.any([a.signal,b.signal,a.signal]);
    const nested = AbortSignal.any(new Set([combined,b.signal,AbortSignal.timeout(60000)]));
    const late = AbortSignal.any([b.signal,a.signal]);
    const reason = Error("first");
    const order = [];
    a.signal.onabort = e => {
        e.stopImmediatePropagation();
        order.push(combined.aborted && nested.reason === reason ? "source" : "wrong");
        b.abort("second");
    };
    combined.onabort = () => order.push("combined");
    nested.onabort = () => order.push("nested");
    check(getEventListeners(b.signal,"abort").length===0,"no public forwarding listeners");
    a.abort(reason);
    check(order.join() === "source,combined,nested" && late.reason===reason,"abort order");
    check(AbortSignal.any([b.signal,a.signal]).reason==="second","pre-aborted input order");
    check(!AbortSignal.any([]).aborted,"empty composite");
    let invalid = false;
    try { AbortSignal.any([a.signal,{}]); } catch (e) { invalid = e instanceof TypeError; }
    check(invalid,"validate all signals");
    const deadline = AbortSignal.timeout(20);
    const byTime = AbortSignal.any([new AbortController().signal,deadline]);
    await new Promise(resolve => { byTime.onabort = resolve; });
    check(byTime.reason === deadline.reason && byTime.reason.name==="TimeoutError","shared timeout reason");
    const idle = AbortSignal.any([AbortSignal.timeout(60000)]);
    idle.onabort = () => { throw Error("detached"); };
    idle.onabort = null;
}
check(bare.Buffer === B && Buffer === B && fs === promises, "alias");
{
    // Shift each boundary through two NEON vectors and the scalar tail.
    const cases = [['"', '\\"'], ["\\","\\\\"], ["\x00","\\u0000"], ["\x1f","\\u001f"],
        ["\n","\\n"], ["\t","\\t"], ["é","é"], ["日","日"], ["😀","😀"], ["\ud800","\\ud800"]];
    for (let n=0; n<=65; n++) {
        const prefix = "x".repeat(n), tail = "a".repeat(65-n);
        for (const [value,escaped] of cases) {
            const raw = prefix+value+tail;
            const quoted = '"'+prefix+escaped+tail+'"';
            const wire = "{"+quoted+":"+quoted+"}";
            check(JSON.stringify({[raw]:raw})===wire, "json quote "+n);
            check(JSON.parse(wire)[raw]===raw, "json scan "+n);
        }
    }
    for (const n of [0, 15, 16, 31, 32, 47, 48, 63, 64]) {
        for (const bad of ["\x00", "\x1f", "\\x", '"']) {
            let rejected = false;
            try { JSON.parse('"' + "ÿ".repeat(n) + bad + "a".repeat(33) + '"'); }
            catch (e) { rejected = e instanceof SyntaxError; }
            check(rejected, "json invalid Latin-1 at "+n);
        }
    }
    const record = {a:1, b:"é", c:{toJSON(){ return "😀"; }}};
    check(JSON.stringify(record, ["c","b"], 2)==='{\n  "c": "😀",\n  "b": "é"\n}', "json indent");
    check(JSON.stringify(record,(k,v)=>k==="b"?undefined:v)==='{"a":1,"c":"😀"}', "json replacer");
    const cycle = {}; cycle.self = cycle;
    let caught = false;
    try { JSON.stringify(cycle); } catch(e) { caught = e instanceof TypeError; }
    check(caught && JSON.parse('{"value":2}',(k,v)=>k==="value"?v*2:v).value===4,"json recovery");
}
{
    const source = Uint8Array.of(99, 49, 50, 51, 99);
    const response = new Response(source.subarray(1, 4));
    source.fill(0);
    const bytes = await response.bytes();
    check(bytes.buffer.byteLength === 3 && bytes.join() === "49,50,51", "body ownership");
    await response.json().then(() => { throw Error("second read"); },
        e => check(e instanceof TypeError, "body consumed"));
    const large = "日😀".repeat(2048);
    const json = new Response("\ufeff" + JSON.stringify({large, n:null}));
    json.text = () => { throw Error("intermediate string"); };
    const obj = await json.json();
    check(obj.large === large && obj.n === null, "byte JSON");
    check(await new Response(Uint8Array.of(34,255,34)).json() === "\ufffd", "JSON UTF-8 replacement");
    check(await new Response("false").json() === false, "JSON scalar");
    for (const input of ["", "{bad", "1\0", "[]x", '"\\u12']) {
        const invalid = new Response(input);
        await invalid.json().then(() => { throw Error("accepted invalid JSON"); },
            e => check(e instanceof SyntaxError && invalid.bodyUsed, "invalid JSON"));
    }
}
const b = B.from("日😀");
check(b.toString("hex") === "e697a5f09f9880" && b.toString() === "日😀", "utf8");
check(B.from("ff01z","hex").toString("base64url") === "_wE", "base64url");
check(B.from("/wE=", "base64").toString("hex") === "ff01", "base64");
for (let n=0; n<130; n++) {
    const input = Buffer.alloc(n);
    for (let i=0; i<n; i++) input[i]=(i*139+n)&255;
    for (const enc of ["base64","base64url"]) {
        const text = input.toString(enc);
        check(Buffer.from(text,enc).equals(input) && Buffer.byteLength(text,enc)===n, enc);
        check(Buffer.from(text.slice(0,1)+" \n!"+text.slice(1),enc).equals(input),"loose");
    }
}
check(Buffer.from("YQ=ignored","base64").toString()==="a" &&
      Buffer.from("A","base64").length===0,"base64 tail");
const big64 = "YWJj".repeat(16385);
check(Buffer.from(big64,"base64").toString("base64")===big64, "large native");
check(Buffer.from("/_8=","base64").toString("hex")==="ffff","mixed alphabet");
const copy = B.from(b), view = b.slice(1);
view[0] = 0;
check(b[1] === 0 && copy[1] === 151 && B.isBuffer(view), "slice");
check(B.concat([copy,copy]).length === 14 && B.alloc(5,"ab").toString() === "ababa", "concat");
const decoder = new TextDecoder("utf8", {fatal:true});
check(decoder.decode(copy.subarray(0,5),{stream:true}) === "日" &&
    decoder.decode(copy.subarray(5)) === "😀", "split UTF-8");
let threw = false;
try {decoder.decode(Uint8Array.of(255));} catch {threw = true;}
check(threw, "fatal");
check(new TextEncoder().encodeInto("日😀",new Uint8Array(4)).read === 1,"encodeInto");
await fs.writeFile("/tmp/bytes",copy);
const read = await fs.readFile("/tmp/bytes");
check(B.isBuffer(read) && read.equals(copy), "fs");
check((await promisify(readFile)("/tmp/bytes")).equals(copy) && await immediate(7)===7,"callback");
const bus = new EventEmitter(), values = [];
{
    const src = Readable.from(["one","two"]);
    const ended = once(src, "end");
    const chunks = [];
    src.addListener("data", chunk => chunks.push(chunk.toString()));
    await ended;
    check(chunks.join() === "one,two", "flow via addListener");
}
{
    const source = new EventEmitter({captureRejections:true}), log = [];
    setMaxListeners(8, source);
    const last = () => log.push("last");
    source.on("newListener", name => { if (name === "x") log.push("+"); });
    source.on("removeListener", name => { if (name === "x") log.push("-"); });
    source.on("x", () => { source.off("x",last); log.push("first"); }).on("x", last);
    check(source.listenerCount("x",last) === 1 && source.getMaxListeners() === 8, "event counts");
    source.emit("x");
    source.emit("x");
    check(log.join() === "+,+,-,first,last,first", "event mutation");
    const captured = once(source, "error");
    source.on(errorMonitor, () => log.push("monitor"));
    source.on("bad", async () => { throw Error("caught"); });
    source.emit("bad");
    check((await captured)[0].message === "caught" && log.pop() === "monitor", "capture rejection");
    const flow = [];
    source.pause = () => flow.push("pause");
    source.resume = () => flow.push("resume");
    const it = on(source, "item", {close:["done"], highWaterMark:4, lowWaterMark:2});
    for (let i=0;i<80;i++) source.emit("item",i);
    for (let i=0;i<80;i++) check((await it.next()).value[0] === i, "event fifo");
    const end = it.next();
    source.emit("done");
    check((await end).done && flow.join() === "pause,resume" && !source.listenerCount("item"), "event close");
    const ctrl = new AbortController();
    ctrl.signal.addEventListener("abort", e=>e.stopImmediatePropagation());
    const pending = on(source,"tick",{signal:ctrl.signal}).next();
    ctrl.abort("stop");
    const error = await pending.catch(e=>e);
    check(error.code === "ABORT_ERR" && error.cause === "stop" &&
          !getEventListeners(source,"tick").length && !source.listenerCount("error"), "event abort");
    const target = new EventTarget(), result = once(target,"test");
    target.dispatchEvent(new Event("test"));
    check((await result)[0].type === "test" && !getEventListeners(target,"test").length, "event target");
}
const fn = n => values.push(n);
bus.on("x",fn).on("x",fn).off("x",fn).prependOnceListener("x",() => fn(0));
const ready = once(bus,"x");
process.nextTick(() => bus.emit("x",1));
check((await ready)[0] === 1 && values.join() === "0,1" && !bus.listenerCount("error"), "events");
check(os.totalmem() >= os.freemem() && os.freemem() > 0 && process.hrtime.bigint() > 0n, "os");
check(posix === path.posix && path === posix, "path aliases");
for (const segment of ["日", "a".repeat(1024), "x\0y", "x\ud800"]) {
    check(path.join("/", "", segment, "tmp", "..", "end/")==="/"+segment+"/end/", "path fallback");
}
check(path.normalize("a/../../b//")==="../b/" && path.join("", "", "x", "", "y")==="x/y",
      "relative path stack");
check(path.join("/a", "b/") === "/a/b/" && path.join("", "x") === "x" &&
      path.join() === "." && path.normalize("") === "." &&
      path.normalize("../../rel") === "../../rel" &&
      path.normalize("/a/../../b") === "/b" &&
      path.resolve("/foo/", "..") === "/" &&
      path.resolve("sub").endsWith("/sub"), "path normalization");
check(path.basename("/a/b/") === "b" && path.basename("file.txt", ".txt") === "file" &&
      path.extname("/a.b/c.txt") === ".txt" && path.extname("..") === "" &&
      path.format({dir:"/", base:"x.txt"}) === "//x.txt" &&
      path.format({root:"/", base:"y"}) === "/y" &&
      path.format(path.parse("/usr/local/bin/cz-js.mjs")) === "/usr/local/bin/cz-js.mjs",
      "path names");
check(path.basename("/a/file.js", "file.js") === "file.js" &&
      path.basename("file.js", "file.js") === "" &&
      path.parse("//x").dir === "/" && path.dirname("//x") === "//" &&
      path.parse("/..").ext === "." && path.extname("/..") === "", "path edge cases");
check(path.format({name:"旅", ext:"ts"}) === "旅.ts" &&
      path.relative("/sd/旅", "/sd/旅行") === "../旅行" &&
      path.resolve("..", "/sd", "旅", "..") === "/sd", "path components");
for (const invalid of [()=>path.format([]), ()=>path.resolve(null), ()=>path.basename("", 1)]) {
    let code;
    try { invalid(); } catch (e) { code = e.code; }
    check(code === "ERR_INVALID_ARG_TYPE", "path validation");
}
check(path.join("/sd","sub","../test.bin")==="/sd/test.bin" &&
    path.relative("/sd/sub","/sd/a")==="../a" && path.extname(".x")==="", "path");
check(format("%s-%d","x",2)==="x-2" && await promisify((n,cb)=>cb(null,n+1))(1)===2,"util");
{
    const order = [];
    async function plus(n) { return this.base + n; }
    plus.hint = 12;
    const cb = callbackify(plus);
    check(cb.length === 2 && cb.name === "plusCallbackified" && cb.hint === 12, "callback metadata");
    const ctx = {base:4};
    const result = new Promise(resolve => cb.call(ctx,5,function(err, n) {
        order.push("callback");
        resolve(!err && this === ctx && n === 9);
    }));
    queueMicrotask(()=>order.push("microtask"));
    check(await result && order.join() === "microtask,callback", "callback tick");
    const rejected = await new Promise(resolve => callbackify(async()=>{ throw null; })(resolve));
    check(rejected.code === "ERR_FALSY_VALUE_REJECTION" && rejected.reason === null, "falsy rejection");
    function api(n, done) { done(null, this.base + n, 8); }
    const wrapped = promisify(api);
    check(promisify(wrapped) === wrapped && await wrapped.call(ctx, 3) === 7, "promisify receiver");
    api[promisify.custom] = 1;
    let code;
    try { promisify(api); } catch(e) { code = e.code; }
    check(code === "ERR_INVALID_ARG_TYPE", "custom validation");
    api[promisify.custom] = plus;
    check(promisify(api) === plus && promisify(plus) === plus, "custom");
    check(format("%s %i %d %f %c%%",{x:"a"},3n,-0,Symbol(),"style") === "{ x: 'a' } 3n -0 NaN %", "format");
    check(formatWithOptions({numericSeparator:true},"%d",1234567.2223) === "1_234_567.222_3", "separator");
    const loop = {}; loop.self = loop;
    check(format("%j",loop)==="[Circular]" && format("%%")==="%%", "format circular");
    let threw = false;
    try { format("%j",1n); } catch(e) { threw = e instanceof TypeError; }
    check(threw && inspect({get a() { throw Error("read"); }}) === "{ a: [Getter] }", "inspect");
    check(promisify(setTimeout) === sleep && await promisify(setImmediate)(8) === 8, "custom timers");
    const ctrl = new AbortController();
    ctrl.signal.addEventListener("abort", e=>e.stopImmediatePropagation());
    const iterator = ticks(2,42,{signal:ctrl.signal});
    check((await iterator.next()).value === 42, "interval");
    const pending = iterator.next();
    ctrl.abort("stop");
    const err = await pending.catch(e=>e);
    check(err.code === "ABORT_ERR" && err.cause === "stop" &&
          getEventListeners(ctrl.signal,"abort").length === 1, "interval abort");
    check((await sleep(1,0,{signal:ctrl.signal}).catch(e=>e)).code === "ABORT_ERR", "preabort");
    check((await sleep("1").catch(e=>e)).code === "ERR_INVALID_ARG_TYPE", "timer validation");
    let fired = false;
    immediate(null,{ref:false}).then(()=>fired=true);
    await scheduler.wait(5);
    check(fired, "unref while active");
    await scheduler.yield();
    sleep(60000,0,{ref:false}).then(()=>{throw Error("unref held VM");});
}
const file = "/sd/stream.bin";
{
    const target = file+".exclusive";
    await fs.writeFile(target,"abc",{flag:"wx"});
    for (const flag of ["wx","ax+","r"]) {
        let code;
        try { await fs.writeFile(target,"bad",{flag}); } catch (e) { code=e.code; }
        check(code===(flag==="r"?"EBADF":"EEXIST"), "write flag "+flag);
    }
    await fs.writeFile(target,"Z",{flag:"r+"});
    await pipeline(Readable.from(["!"]),createWriteStream(target,{flags:"a"}));
    check(await fs.readFile(target,"utf8")==="Zbc!", "overwrite prefix and append stream");
    await fs.appendFile(target,"new",{flag:"w"});
    check(await fs.readFile(target,"utf8")==="new","append flag override");
    await fs.unlink(target);
}
const upper = new Transform({
    transform(b,enc,cb) { setTimeout(()=>cb(null,b.toString().toUpperCase()),1); },
    flush(cb) { cb(null,"!"); }
});
await pipeline(Readable.from(["ab","cd"]), upper, new PassThrough(),
    createWriteStream(file,{atomic:true,highWaterMark:1}));
check(await fs.readFile(file,"utf8")==="ABCD!", "stream");
{
    const events=[], parts=[];
    const source=Readable.from(["a","b","c"]);
    const upper=new Transform({highWaterMark:1,
        transform(b,enc,cb) { setTimeout(()=>cb(null,b.toString().toUpperCase()),1); },
        flush(cb) { cb(null,"!"); }
    });
    const sink=new Writable({highWaterMark:1,write(chunk,enc,done) {
        parts.push(chunk.toString());
        setTimeout(done,2);
    }});
    sink.on("pipe",from=>{ if (from===upper) events.push("pipe"); });
    sink.on("unpipe",from=>{ if (from===upper) events.push("unpipe"); });
    const done=finished(sink);
    check(source.pipe(upper).pipe(sink)===sink,"pipe return");
    await done;
    check(parts.join("")==="ABC!" && events.join()==="pipe,unpipe" &&
        !upper.listenerCount("data") && !sink.listenerCount("drain") &&
        upper.writableFinished && upper.readableEnded,"pipe lifecycle "+events+" "+parts);
    const pass=new PassThrough({highWaterMark:1});
    const manual=[];
    const closed=finished(pass);
    pass.on("data",chunk=>manual.push(chunk.toString()));
    check(!pass.write("x") && pass.writableNeedDrain,"manual drain");
    pass.end("y");
    await closed;
    check(manual.join("")==="xy" && !pass.writableLength,"manual passthrough");
}
{
    const sent=[],slow=[],fast=[];
    const source=Readable.from((function*(){
        for (let i=0;i<4;i++) {
            if (sent.length!==slow.length) throw Error("read ahead");
            sent.push(i);
            yield String(i);
        }
    })());
    const a=new Writable({highWaterMark:1,write(b,enc,cb) {
        setTimeout(()=>{ slow.push(b.toString()); cb(); },4);
    }});
    const b=new Writable({highWaterMark:1,write(chunk,enc,cb) {
        fast.push(chunk.toString()); cb();
    }});
    const complete=finished(a);
    source.pipe(a);
    source.pipe(b,{end:false});
    await complete;
    check(!b.writableEnded && slow.join("")==="0123" && fast.join("")==="0123","multi pipe");
    const close=finished(b);
    b.end();
    await close;
}
{
    const src=Readable.from(["x","y","z"]);
    let release;
    const waiting=new Writable({highWaterMark:1,write(chunk,enc,done){ release=done; }});
    const copy=[];
    const other=new Writable({write(chunk,enc,done){copy.push(chunk.toString()); done();}});
    const complete=finished(other);
    src.pipe(waiting);
    src.pipe(other);
    await new Promise(resolve=>src.once("pause",resolve));
    src.unpipe(waiting);
    release();
    waiting.end();
    await complete;
    check(copy.join("")==="xyz" && !waiting.listenerCount("drain"),"unpipe blocked");
}
{
    const old = await fs.readFile(file,"utf8");
    const sink = createWriteStream(file,{highWaterMark:1});
    const failure = finished(sink).catch(e=>e);
    const bad = new Transform({highWaterMark:1,transform(chunk,enc,done) {
        if (chunk.toString()==="bad") done(Error("bad block"));
        else done(null,chunk);
    }});
    Readable.from(["part","bad"]).pipe(bad).pipe(sink);
    check((await failure)?.message==="bad block" && sink.closed &&
        await fs.readFile(file,"utf8")===old,"pipe rollback");
}
console.log("pipe-ok");
{
    const record={name:"日本",length:4000000};
    const input=[record,0,false,undefined,""];
    const output=[];
    let ready;
    const sink=new Writable({objectMode:true,highWaterMark:2,write(value,enc,done) {
        output.push(value);
        if (value===record) ready=done;
        else done();
    }});
    check(sink.write(record) && !sink.write(0) && sink.writableLength===2 &&
          sink.writableNeedDrain,"object pressure");
    const drained=once(sink,"drain");
    ready();
    await drained;
    check(sink.writableLength===0 && !sink.writableNeedDrain,"object drain");
    const complete=finished(sink);
    Readable.from(input.slice(2)).pipe(sink);
    await complete;
    check(output.length===input.length && input.every((v,i)=>output[i]===v),"object identity");
    const one=new PassThrough({objectMode:true});
    check(one.readableHighWaterMark===16 && one.writableHighWaterMark===16,"object defaults");
    const original=Readable.from([record]);
    check(original.readableObjectMode && original.readableHighWaterMark===1,"from defaults");
    for await (const value of original.pipe(one)) check(value===record,"pass identity");
    const byteSource=Readable.from(["日",new Uint16Array([65])],{objectMode:false});
    let count=0;
    for await (const b of byteSource) {
        check(Buffer.isBuffer(b),"byte source");
        count+=b.length;
    }
    check(count===5,"view bytes");
    const parse=new Transform({readableObjectMode:true,readableHighWaterMark:1,
        transform(chunk,encoding,done) {
            if (!Buffer.isBuffer(chunk) || encoding!=="buffer") return done(Error("binary input"));
            this.push({n:chunk[0]});
            done();
        }});
    const format=new Transform({writableObjectMode:true,writableHighWaterMark:1,
        transform(row,encoding,done){done(null,String(row.n)+"\n");}});
    check(!parse.writableObjectMode && parse.readableObjectMode && !format.readableObjectMode &&
          format.writableObjectMode && format.writableHighWaterMark===1,"mixed modes");
    const path="/sd/object-mode.txt";
    await pipeline(Readable.from(["a","b"]),parse,format,createWriteStream(path));
    check(await fs.readFile(path,"utf8")==="97\n98\n","object conversion");
    for (const [items,code] of [[[record],"ERR_INVALID_ARG_TYPE"],[["part",null],"ERR_STREAM_NULL_VALUES"]]) {
        const failure=await pipeline(Readable.from(items),createWriteStream(path)).catch(e=>e);
        check(failure?.code===code && await fs.readFile(path,"utf8")==="97\n98\n","object rollback "+failure);
    }
    await fs.unlink(path);
    for (const [call,code] of [
        [()=>new Writable({highWaterMark:-1}),"ERR_INVALID_ARG_VALUE"],
        [()=>new Transform({readableHighWaterMark:1.5}),"ERR_INVALID_ARG_VALUE"],
        [()=>new Writable({objectMode:true}).write(null),"ERR_STREAM_NULL_VALUES"]
    ]) {
        let error;
        try { call(); } catch(e) { error=e.code; }
        check(error===code,"invalid object stream "+error);
    }
}
console.log("objects-ok");
{
    const reason = Error("stop");
    const stopped = AbortSignal.abort(reason);
    for (const options of [true,false]) {
        const sink = createWriteStream(file,options ? {} : {signal:stopped});
        const e = await pipeline(["never"],sink,options ? {signal:stopped} : {}).catch(e=>e);
        check(sink.closed && e?.code==="ABORT_ERR" && e.cause===reason,
              "before open "+options+" "+sink.closed+" "+e?.code+" "+e);
    }
    const ctrl = new AbortController();
    const dest = createWriteStream(file,{highWaterMark:1});
    let inner;
    async function* source({signal}) {
        inner=signal;
        yield "part";
        ctrl.abort(reason);
        yield "more";
    }
    const err = await pipeline(source,dest,{signal:ctrl.signal}).catch(e=>e);
    check(dest.closed && err?.cause===reason && inner.aborted &&
        await fs.readFile(file,"utf8")==="ABCD!","cancel after write");
    const waiting = new AbortController();
    const sink = createWriteStream(file);
    const watch = finished(sink,{signal:waiting.signal}).catch(e=>e);
    waiting.abort(reason);
    check((await watch).cause===reason && !sink.destroyed,"cancel observer");
    const lifecycle = new AbortController();
    const done = new Promise((resolve,reject)=>observe(sink,e=>e ? reject(e) : resolve()));
    await pipeline([Readable.from(["AB"]),addAbortSignal(lifecycle.signal,sink)],{end:false});
    check(!sink.writableEnded && await fs.readFile(file,"utf8")==="ABCD!","defer commit");
    sink.end("CD!");
    await done;
    await finished(sink);
    check(!getEventListeners(lifecycle.signal,"abort").length,"detached stream signal");
    const block = new AbortController();
    const delayed = new Writable({highWaterMark:1,write(){block.abort(reason);}});
    const failure = await pipeline(["waiting"],delayed,{signal:block.signal}).catch(e=>e);
    check(failure?.cause===reason && delayed.closed,"abort drain");
}
const broken = new Transform({transform(b,enc,cb) {
    if (b[0]===120) cb(Error("broken")); else cb(null,b);
}});
let failed = false;
try {
    await pipeline(Readable.from(["part","x"]), broken, createWriteStream(file,{highWaterMark:1}));
} catch (e) { failed = e.message==="broken"; }
check(failed && await fs.readFile(file,"utf8")==="ABCD!", "failed stream");
const big = Buffer.alloc(98304, 97);
const packed = z.gzipSync(big);
check(z.inflateSync(z.deflateSync("日")).toString()==="日", "deflate");
check(z.inflateRawSync(z.deflateRawSync(big)).equals(big), "raw");
check(z.unzipSync(Buffer.from("789ccb48cdc9c90700062c0215","hex")).toString()==="hello", "fixture");
check(z.gunzipSync(Buffer.concat([z.gzipSync("a"),z.gzipSync("b")])).toString()==="ab", "members");
check((await promisify(z.gunzip)(await promisify(z.gzip)("foo"))).toString()==="foo","callbacks");
let limited=false;
try { z.gunzipSync(packed,{maxOutputLength:100}); } catch (e) { limited=e instanceof RangeError; }
check(limited,"output limit");
for (const corrupt of [packed.subarray(0,-1),Buffer.from(packed)]) {
    if (corrupt.length===packed.length) corrupt[corrupt.length-8]^=1;
    let rejected = false;
    try { await pipeline(Readable.from([corrupt]),createGunzip(),createWriteStream(file)); }
    catch { rejected = true; }
    check(rejected && await fs.readFile(file,"utf8")==="ABCD!", "gzip rollback");
}
await pipeline(Readable.from(Array.from(packed,b=>Uint8Array.of(b))),createGunzip(),
    createWriteStream(file,{highWaterMark:1}));
check((await fs.readFile(file)).equals(big),"fragmented gzip");
await fs.unlink(file);
const hash = createHash("sha256").update("a").update(Buffer.from("bc"));
check(hash.digest("base64")==="ungWv48Bz+pBQUDeXa4iI7ADYaOWF3qctBD/YfIAFa0=", "sha256");
let rejected = false;
try { hash.digest(); } catch { rejected = true; }
check(rejected, "repeated digest");
check(createHmac("sha256","Jefe").update("what do ya want for nothing?").digest("hex")===
    "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843","hmac");
const sha512 = Buffer.from(await crypto.subtle.digest("SHA-512",Buffer.from("abc")));
check(sha512.length===64 && sha512.toString("hex").startsWith("ddaf35a193617aba"), "subtle");
const random = randomBytes(16);
check(timingSafeEqual(random,Buffer.from(random)) && crypto.randomUUID()[14]==="4", "random");
createHash("sha384").update("abandoned");
const u = new URL("../a?q=one+two&q=3","https://EXAMPLE.org:443/x/y");
check(u.searchParams.getAll("q").join()==="one two,3","params");
check(new URL("http://host/a/%2E./b").pathname==="/b" &&
      new URL("http://host/a//b").pathname==="/a//b" &&
      new URLSearchParams("?a=b=c").get("a")==="b=c" &&
      new URLSearchParams("flag").get("flag")==="" &&
      new URLSearchParams("?=a").get("")==="a","URL segments and single pair");
u.searchParams.set("q","a b");
u.searchParams.append("k","日");
check(u.href==="https://example.org/a?q=a+b&k=%E6%97%A5","url");
check(fileURLToPath(pathToFileURL("/sd/字#1%"))==="/sd/字#1%","file URL");
import qs, {parse as parseQuery} from "node:querystring";
import {createRequire as queryRequire} from "node:module";
{
    if (queryRequire(import.meta.url)("querystring") !== qs || qs.decode !== parseQuery)
        throw Error("querystring alias");
    const encoded = qs.stringify({q:["a b","猫"],v:1e21,ok:true,empty:null});
    if (encoded !== "q=a%20b&q=%E7%8C%AB&v=1e%2B21&ok=true&empty=") throw Error("query encode "+encoded);
    const query = parseQuery(encoded+"&__proto__=safe&bad=%FF+%ZZ");
    if (Object.getPrototypeOf(query)!==null || query.__proto__!=="safe" ||
        query.q.join(",")!=="a b,猫" || query.bad!=="\ufffd %ZZ") throw Error("query decode");
    const many = "x=1&".repeat(1001);
    if (parseQuery(many).x.length!==1000 || parseQuery(many,"&","=",{maxKeys:0}).x.length!==1001)
        throw Error("query maxKeys");
    const custom = parseQuery("a::b+c;;d::e",";;","::",{maxKeys:1,decodeURIComponent:s=>s.toUpperCase()});
    if (custom.A!=="B%20C" || "D" in custom) throw Error("query custom");
    const params = new URLSearchParams("?q=100%&v=%FF+%41&flag&v=~");
    if (params.get("q")!=="100%" || params.toString()!=="q=100%25&v=%EF%BF%BD+A&flag=&v=%7E")
        throw Error("form decode "+params);
    const target = new URL("http://localhost/?q=a%20b");
    const live = target.searchParams;
    if (live.toString()!=="q=a+b" || target.search!=="?q=a%20b") throw Error("form read");
    target.search="?z=0&b=2&b=3";
    live.delete("b","2");
    live.set("z","\ud800");
    for (let i=0;i<64;i++) live.append("a",i);
    live.sort();
    if (live.size!==66 || live.getAll("a")[63]!=="63" || !target.href.endsWith("&b=3&z=%EF%BF%BD"))
        throw Error("form live sort");
}
import decoderModule, {StringDecoder} from "node:string_decoder";
import {StringDecoder as BareDecoder} from "string_decoder";
{
    if (decoderModule.StringDecoder!==StringDecoder || BareDecoder!==StringDecoder ||
        queryRequire(import.meta.url)("string_decoder")!==decoderModule) throw Error("decoder aliases");
    const value="\ufeff日本🙂A";
    for (const enc of ["utf8","ucs-2","binary","ascii","hex","base64","base64url"]) {
        const input = Buffer.from(value,enc==="ucs-2"?"utf16le":"utf8");
        const expected = input.toString(enc);
        const d = new StringDecoder(enc);
        for (let at=0;at<=input.length;++at) {
            const part = Buffer.from(input.subarray(0,at));
            const first = d.write(new DataView(part.buffer,part.byteOffset,part.length));
            part.fill(0);
            const last = d.end(input.subarray(at));
            if (first+last!==expected || d.end()!=="") throw Error("decoder boundary "+enc+" "+at);
        }
    }
    const utf = new StringDecoder();
    for (const [hex,result] of [["e28241","\ufffdA"],["eda080","\ufffd\ufffd\ufffd"],
                                 ["e697a5f09f9982f090","日🙂\ufffd"]]) {
        const input = Buffer.from(hex,"hex");
        if (input.toString()!==result || new TextDecoder().decode(input)!==result)
            throw Error("native UTF-8 "+hex);
    }
    for (const [hex,result] of [["e282","\ufffd"],["e080","\ufffd\ufffd"],["f09f","\ufffd"]]) {
        if (utf.write(Buffer.from(hex,"hex"))!=="" || utf.end()!==result)
            throw Error("decoder incomplete "+hex);
    }
    if (utf.write(Uint8Array.of(0xe2))!=="" || utf.end(Uint8Array.of(0x82,65))!=="\ufffdA")
        throw Error("invalid continuation");
    const b64 = new StringDecoder("base64url");
    if (b64.write(Uint8Array.of(255,255))!=="" || b64.end()!=="__8") throw Error("base64url tail");
    const u16 = new StringDecoder("utf16le");
    if (u16.write(Buffer.from("3dd8","hex"))!=="" || u16.end(Buffer.from("42de","hex"))!=="🙂")
        throw Error("surrogate pair");
}
console.log("builtins-ok");
