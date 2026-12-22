import fs from "node:fs/promises";
import {promises} from "node:fs";
import http from "node:http";
import https from "node:https";
import net from "node:net";
import {getEventListeners} from "node:events";
import {pipeline,finished} from "node:stream/promises";
import {Readable,PassThrough} from "node:stream";
import {createWriteStream} from "node:fs";
import {gzipSync, deflateSync, deflateRawSync, createGunzip} from "node:zlib";
function check(condition, what) { if (!condition) throw Error(what); }
async function fails(p, code) {
    try { await p; } catch (e) { if (!code || code === e.code || code === e.name) return; throw e; }
    throw Error("expected rejection " + code);
}
for (const root of ["/tmp","/sd"]) {
    const dir = root + "/async-test", file = dir + "/file";
    await fs.mkdir(dir, {recursive:true});
    await fs.writeFile(file, "old");
    const data = new Uint8Array(65536);
    data[15] = 255;
    const pending = fs.writeFile(file, data);
    data[15] = 0;
    await Promise.all([pending, promises.appendFile(file, "字")]);
    const b = await fs.readFile(file);
    check(b.length === 65539 && b[15] === 255, "binary");
    await fs.writeFile(file, "日本");
    await fs.appendFile(file, "語");
    check(await fs.readFile(file, "utf8") === "日本語", "text");
    await fails(fs.writeFile(dir, "bad"), "EISDIR");
    await fails(fs.rmdir(file), "ENOTDIR");
    check((await fs.stat(file)).size === 9, "stat");
    await fs.rename(file, file + "2");
    await fs.writeFile(file, "replacement");
    await fs.rename(file, file + "2");
    check(await fs.readFile(file + "2", "utf8") === "replacement", "replace");
    await fs.access(file + "2");
    check((await fs.readdir(dir)).join() === "file2", "list");
    await fs.unlink(file + "2");
    await fails(fs.readFile(file), "ENOENT");
    await fs.rmdir(dir);
    console.log("files-ok", root);
}
const file = "/sd/result";
await fs.writeFile(file, "old");
const listen = server => new Promise(ok => server.listen(0, ok));
const url = server => "http://localhost:" + server.address().port;
const raw = net.createServer(socket => socket.on("error", e => {
    if (e.code !== "ECONNRESET") throw e;
}).once("data", () =>
    socket.end("HTTP/1.1 200 OK\r\nContent-Length: 50000\r\n\r\n" + "a".repeat(32768))));
await listen(raw);
const truncated = await fetch(url(raw));
await fails((async () => fs.writeFile(file, await truncated.text()))());
await fails(fs.writeFile(file, (await fetch(url(raw))).body));
check(await fs.readFile(file, "utf8") === "old", "partial commit");
raw.close();
console.log("truncation-ok");
for (const web of [http,https]) {
    const server = web.createServer({}, (req, res) => {
        let body = "";
        req.setEncoding("utf8");
        req.on("data", s => body += s);
        req.on("end", async () => {
            if (req.url === "/encoding") return res.end(req.headers["accept-encoding"]);
            if (req.url === "/archive") return res.end(gzipSync("piped data"));
            if (req.url === "/layers")
                return res.writeHead(200, {"Content-Encoding":"gzip,".repeat(5)+"gzip"}).end("data");
            if (req.url === "/unknown")
                return res.writeHead(200, {"Content-Encoding":"unknown, gzip"}).end(gzipSync("data"));
            if (req.url === "/stack") {
                const data = deflateSync(gzipSync('{"value":"圧縮"}'));
                res.writeHead(200, {"Content-Encoding":"GZip, deflate"});
                res.write(data.subarray(0,1));
                return res.end(data.subarray(1));
            }
            if (req.url === "/raw")
                return res.writeHead(200, {"Content-Encoding":"deflate"}).end(deflateRawSync("raw"));
            if (req.url === "/broken" || req.url === "/pending") {
                const data = gzipSync(Buffer.alloc(65536, 120));
                res.writeHead(200, {"Content-Encoding":"gzip"});
                if (req.url === "/pending") return res.write(data.subarray(0,2));
                data[data.length-8] ^= 1;
                return res.end(data);
            }
            if (req.url === "/move") return res.writeHead(302, {location:"/404"}).end();
            if (req.url === "/404") return res.writeHead(404).end("missing");
            res.writeHead(201, {"X-test":"true"});
            res.write('{"value":"');
            if (req.url === "/abort") return;
            const old = await fs.readFile(file, "utf8");
            setTimeout(() => res.end(old + body + '"}'), 10);
        });
    });
    await listen(server);
    const base = url(server).replace("http:", web === http ? "http:" : "https:");
    const agent = new web.Agent({keepAlive:true});
    const oldSignal = new AbortController();
    const previous = await new Promise((resolve,reject)=>{
        const req = web.get(base+"/404",{agent,signal:oldSignal.signal},msg=>{
            msg.on("end",()=>resolve(req.socket));
        });
        req.on("error",reject);
    });
    check(getEventListeners(oldSignal.signal,"abort").length===0,"signal retained");
    const reason = Error("request stopped");
    await new Promise((resolve,reject)=>{
        const req = web.get(base,{agent,signal:AbortSignal.abort(reason)});
        let err;
        req.on("error",e=>{ err=e; });
        req.once("close",()=>{
            if (req.destroyed && err?.cause===reason && err.code==="ABORT_ERR") resolve();
            else reject(Error("pre-abort"));
        });
    });
    await new Promise((resolve,reject)=>{
        const ctl = new AbortController();
        ctl.signal.addEventListener("abort",e=>e.stopImmediatePropagation());
        const events = [];
        const req = web.get(base+"/abort",{agent,signal:ctl.signal},msg=>{
            msg.on("data",()=>{
                events.push("data");
                ctl.abort(reason);
            });
            msg.on("end",()=>reject(Error("partial response ended")));
            msg.on("aborted",()=>events.push("aborted"));
            msg.on("error",err=>{
                if (err.code==="ECONNRESET" && err.cause?.cause===reason) events.push("reset");
            });
            msg.on("close",()=>{
                if (msg.aborted && msg.destroyed && !msg.complete &&
                    events.join()==="data,error,aborted,close,reset") resolve();
                else reject(Error("abort events "+events));
            });
        });
        check(req.reusedSocket && req.socket===previous,"pre-abort consumed pool");
        oldSignal.abort();
        req.on("error",err=>{
            if (err.name==="AbortError" && err.code==="ABORT_ERR" && err.cause===reason)
                events.push("error");
            else reject(err);
        });
        req.on("close",()=>events.push("close"));
    });
    check(!Object.keys(agent.sockets).length && !Object.keys(agent.freeSockets).length,"aborted pool");
    agent.destroy();
    const response = await fetch(new Request(base, {method:"POST", body:"追加",
                                                     signal:AbortSignal.timeout(60000)}));
    check(response.ok && response.headers.get("X-TEST") === "true", "headers");
    check((await response.json()).value === "old追加", "json");
    check(await (await fetch(base+"/encoding")).text()==="gzip, deflate","negotiation");
    {
        const response=await fetch(base+"/archive");
        const sink=createWriteStream(file+".new",{highWaterMark:1});
        const done=finished(sink);
        const inflate=createGunzip();
        Readable.fromWeb(response.body).pipe(inflate).pipe(sink);
        await done;
        check(inflate.closed && !response.body.locked &&
            await fs.readFile(file+".new","utf8")==="piped data","fetch pipe");
        await fs.unlink(file+".new");
    }
    {
        const waiting=await fetch(base+"/abort");
        const cancel=new AbortController();
        const sink=createWriteStream(file,{signal:cancel.signal});
        const done=finished(sink).catch(e=>e);
        const pass=new PassThrough();
        Readable.fromWeb(waiting.body).pipe(pass).pipe(sink);
        setTimeout(()=>cancel.abort(),20);
        check((await done).code==="ABORT_ERR" && !waiting.body.locked && pass.destroyed &&
              await fs.readFile(file,"utf8")==="old","blocked pipe rollback");
    }
    check(await (await fetch(base+"/encoding",{headers:{range:"bytes=0-"}})).text()==="identity","range");
    check(await (await fetch(base+"/encoding",{headers:{"Accept-Encoding":"identity"}})).text()==="identity","override");
    await fails(fetch(base+"/layers"), "TypeError");
    check((await (await fetch(base+"/unknown")).bytes())[0]===31, "partial decoding");
    const stacked = await fetch(base+"/stack");
    check(stacked.headers.get("content-encoding")==="GZip, deflate" &&
          (await stacked.json()).value==="圧縮","stacked encoding");
    check(await (await fetch(base+"/raw")).text()==="raw","raw deflate");
    check(await (await fetch(base+"/raw",{method:"HEAD"})).text()==="","HEAD");
    await fails(fs.writeFile(file, (await fetch(base+"/broken")).body));
    check(await fs.readFile(file,"utf8")==="old","compressed rollback");
    const reader = (await fetch(base+"/pending")).body.getReader();
    const reading = reader.read();
    await new Promise(ok => setTimeout(ok, 10));
    await reader.cancel();
    check((await reading).done,"cancel closes pending web read");
    reader.releaseLock();
    await fails(response.text(), "TypeError");
    const missing = await fetch(base + "/move");
    check(missing.redirected && !missing.ok && missing.status === 404 &&
          await missing.text() === "missing", "redirect");
    const controller = new AbortController();
    controller.signal.addEventListener("abort",e=>e.stopImmediatePropagation());
    const stopped = new AbortController();
    stopped.abort();
    await fails(fetch(base, {signal:stopped.signal}), "AbortError");
    const aborted = await fetch(base + "/abort", {signal:controller.signal});
    controller.abort();
    await fails(aborted.arrayBuffer(), "AbortError");
    const download = await fetch(base, {method:"POST",body:"stream"});
    await fs.writeFile(file + ".new", download.body);
    check(await fs.readFile(file + ".new","utf8") === '{"value":"oldstream"}', "stream body");
    await fs.unlink(file + ".new");
    const shared = AbortSignal.any([new AbortController().signal,AbortSignal.timeout(60000)]);
    const stream = await fetch(base, {method:"POST",body:"shared",signal:shared});
    await fs.writeFile(file + ".new",stream.body,{signal:shared});
    check(getEventListeners(shared,"abort").length===0 &&
          await fs.readFile(file+".new","utf8")==='{"value":"oldshared"}',"shared signal cleanup");
    await fs.unlink(file+".new");
    const slow = new AbortController();
    const pending = await fetch(base + "/abort", {signal:AbortSignal.any([slow.signal,AbortSignal.timeout(60000)])});
    setTimeout(() => slow.abort(), 20);
    await fails(fs.writeFile(file, pending.body), "AbortError");
    for (const save of [fs.writeFile,fs.appendFile]) {
        const blocked = await fetch(base+"/abort");
        const stop = new AbortController();
        setTimeout(()=>stop.abort("stop save"),20);
        const signal = AbortSignal.any([stop.signal,AbortSignal.timeout(60000)]);
        await fails(save(file,blocked.body,{signal}),"ABORT_ERR");
        check(!blocked.body.locked && await fs.readFile(file,"utf8")==="old","file abort");
    }
    const exclusive = await fetch(base+"/abort");
    await fails(fs.writeFile(file,exclusive.body,{flag:"wx"}),"EEXIST");
    check(!exclusive.body.locked && await fs.readFile(file,"utf8")==="old","exclusive body");
    const suffix = await fetch(base,{method:"POST",body:"add"});
    await fs.appendFile(file,suffix.body);
    check(await fs.readFile(file,"utf8")==='old{"value":"oldadd"}',"stream append");
    await fs.writeFile(file,"old");
    for (const asOption of [true,false]) {
        const waiting = await fetch(base+"/abort");
        const stop = new AbortController();
        const options = {signal:stop.signal};
        const sink = createWriteStream(file,asOption ? {} : options);
        const cause = Error("cancel transfer");
        setTimeout(()=>stop.abort(cause),25);
        const err = await pipeline(waiting.body,sink,asOption ? options : {}).catch(e=>e);
        check(err?.code==="ABORT_ERR" && err.cause===cause && sink.closed &&
              !waiting.body.locked && await fs.readFile(file,"utf8")==="old","pipeline rollback");
    }
    const stalled = await fetch(base + "/abort");
    await fails(pipeline(stalled.body,createWriteStream("/sd")), "EISDIR");
    check(!stalled.body.locked, "pipeline left a locked reader");
    check(await fs.readFile(file,"utf8") === "old", "abort commit");
    check(!(await fs.readdir("/sd")).some(n => /^CZS.*TMP$/i.test(n)), "stage leak");
    await fails((async () => (await fetch(base + "/abort",
        {signal:AbortSignal.timeout(40)})).text())(), "TimeoutError");
    server.close();
    console.log("fetch-ok", web === http ? "http" : "https");
}
await fs.rm(file);
console.log("async-ok");
