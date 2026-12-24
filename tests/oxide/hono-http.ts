// Same Hono TS graph as the zcode fixture. No diagnostic VM bridge.
import { Hono } from "./zhono/preset/tiny.ts";
import http from "node:http";
import type { Socket } from "node:net";

const local = process.argv.length === 2;
const [host, peer, key] = local ? ["127.0.0.1", "127.0.0.1", "loop"] : process.argv.slice(2);
if (!host || !peer || !key) throw Error("expected local IP, peer IP and token");
const url = "http://" + host + ":8123";
const app = new Hono();
type Row = {id:number, temp:number, rpm:number, on:boolean};
let accepted = 0;
app.post("/ingest", async c => {
    const rows = await c.req.json<Row[]>();
    let sum = 0, active = 0, high = -Infinity;
    for (const row of rows) {
        if (row.on) { sum += row.rpm; active++; }
        high = Math.max(high, row.temp);
    }
    accepted++;
    return c.json({n:rows.length, sum, high, active, first:rows[0].id,
                   accepted, items:accepted*rows.length});
});

let open = 0, connections = 0, total = 0, gap = 0, body = 0, work = 0, last = 0;
let stop!: (status:string) => void;
const done = new Promise<string>(resolve => { stop = resolve; });
const server = http.createServer((req, res) => {
    const fail = () => { res.statusCode = 400; res.end("bad"); };
    if (req.headers["x-bench"] !== key) return fail();
    if (req.url === "/start") {
        last = performance.now();
        total = gap = body = work = 0;
        return res.end(String(open));
    }
    if (req.url === "/finish") {
        const m = process.memoryUsage();
        return res.end([open,connections,total,m.rss,m.peakRss,m.heapUsed,gap,body,work].join(" "));
    }
    if (req.url === "/stop") {
        // finish precedes the socket write barrier. Wait for the peer's
        // connection to close before destroying remaining idle sockets.
        res.setHeader("Connection", "close");
        req.socket.once("close", () => stop("ok"));
        return res.end("bye");
    }
    const size = Number(req.headers["content-length"]);
    if (req.url !== "/ingest" || req.method !== "POST" || !(size > 0 && size <= 4096)) return fail();
    const t = performance.now();
    gap = Math.max(gap, Math.round((t-last)*1000));
    last = t;
    let data = "";
    req.on("data", (b:Buffer) => { if (data.length <= 4096) data += b.toString(); });
    req.on("end", async () => {
        if (data.length > 4096) return fail();
        const u = performance.now();
        body = Math.max(body, Math.round((u-t)*1000));
        try {
            const reply = await app.fetch(new Request(url + "/ingest", {method:"POST", body:data}));
            const text = await reply.text();
            work = Math.max(work, Math.round((performance.now()-u)*1000));
            total++;
            res.statusCode = reply.status;
            res.setHeader("Content-Type","application/json");
            res.end(text);
        } catch (err) { console.log(String(err)); fail(); }
    });
});
server.on("connection", (s:Socket) => {
    if (s.remoteAddress !== peer) { s.destroy(); return; }
    open++;
    connections++;
    s.once("close", () => { open--; });
});
server.keepAliveTimeout = 15000;
server.maxConnections = 16;
await new Promise<void>((ok,no) => { server.once("error",no); server.listen(8123,host,ok); });
const timer = setTimeout(() => stop("timeout"),90000);
console.log("WIFI-READY");
try {
    if (local) {
        for (let i=1; i<=4; i++) {
            const r = await fetch(url + "/ingest", {method:"POST", headers:{"x-bench":key},
                body:JSON.stringify([{id:i,temp:20,rpm:500,on:true}])});
            const o = await r.json() as any;
            if (r.status !== 200 || o.sum !== 500 || o.first !== i || o.accepted !== i) throw Error("bad Hono response");
        }
        stop("ok");
    }
    console.log("WIFI-END",await done,connections,total);
} finally {
    clearTimeout(timer);
    server.closeAllConnections();
    await new Promise<void>((ok,no) => server.close(err => err ? no(err) : ok()));
}
