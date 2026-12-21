import fs from "node:fs/promises";
import {promises} from "node:fs";
import http from "node:http";
import https from "node:https";
import net from "node:net";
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
    const response = await fetch(new Request(base, {method:"POST", body:"追加",
                                                     signal:AbortSignal.timeout(60000)}));
    check(response.ok && response.headers.get("X-TEST") === "true", "headers");
    check((await response.json()).value === "old追加", "json");
    await fails(response.text(), "TypeError");
    const missing = await fetch(base + "/move");
    check(missing.redirected && !missing.ok && missing.status === 404 &&
          await missing.text() === "missing", "redirect");
    const controller = new AbortController();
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
    const slow = new AbortController();
    const pending = await fetch(base + "/abort", {signal:slow.signal});
    setTimeout(() => slow.abort(), 20);
    await fails(fs.writeFile(file, pending.body), "AbortError");
    check(await fs.readFile(file,"utf8") === "old", "abort commit");
    check(!(await fs.readdir("/sd")).some(n => /^CZS.*TMP$/i.test(n)), "stage leak");
    await fails((async () => (await fetch(base + "/abort",
        {signal:AbortSignal.timeout(40)})).text())(), "TimeoutError");
    server.close();
    console.log("fetch-ok", web === http ? "http" : "https");
}
await fs.rm(file);
console.log("async-ok");
