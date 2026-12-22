import fs from "node:fs/promises";
import http from "node:http";
const path = "/sd/download.bin";
await fs.writeFile(path, "old");
const chunk = new Uint8Array(8192).fill(0xa5);
let resume;
const server = http.createServer((req,res) => {
    let left = 384;
    function produce() {
        while (left) {
            left--;
            if (!res.write(chunk)) return res.once("drain", produce);
        }
        res.end();
    }
    res.write(chunk);
    res.write(chunk);
    left -= 2;
    resume = produce;
});
await new Promise(ok => server.listen(0,ok));
const url = "http://localhost:" + server.address().port;
const response = await fetch(url);
const saved = fs.writeFile(path, response.body);
await new Promise(ok => setTimeout(ok, 40));
if (await fs.readFile(path, "utf8") !== "old") throw Error("early publication");
if ((await fs.readdir("/sd")).some(name => /^CZS.*TMP$/i.test(name))) throw Error("visible stage");
console.log("stream-old-ok");
resume();
await saved;
if ((await fs.stat(path)).size !== 3145728) throw Error("size");
server.close();
console.log("stream-saved");
