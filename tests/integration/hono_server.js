// Single-request loopback fixture. No external listening or persistent server.
import http from "node:http";
import { Hono } from "./dist/index.js";

const app = new Hono();
app.get("/ping/:id", c => c.json({id: c.req.param("id")}));
const host = "127.0.0.1";
const server = http.createServer(async (req, res) => {
    const response = await app.fetch(new Request("http://" + host + req.url));
    res.writeHead(response.status, {"Content-Type": response.headers.get("content-type")});
    res.end(await response.text());
});
const watchdog = setTimeout(() => { throw Error("HTTP timeout"); }, 5000);
server.listen(0, host, () => {
    const ready = Math.round(process.uptime() * 1e6);
    const rss = process.memoryUsage.rss();
    const peak = process.memoryUsage().peakRss;
    http.get({host, port: server.address().port, path: "/ping/42", agent: false}, res => {
        let body = "";
        res.on("data", chunk => { body += chunk.toString(); });
        res.on("end", () => {
            if (res.statusCode !== 200 || JSON.parse(body).id !== "42") throw Error(body);
            clearTimeout(watchdog);
            console.log("hono-ok", ready, rss, peak, process.memoryUsage().peakRss);
            server.close();
        });
    }).on("error", err => { throw err; });
});
