import fs from "node:fs/promises";
import { setImmediate as yieldNow } from "node:timers/promises";

async function check(dir: string) {
    const path = dir + "/oxide-fs.txt";
    await fs.writeFile(path, "old");
    const file = await fs.open(path, "w");
    await file.writeFile("更新");
    await file.sync();
    if (await fs.readFile(path, "utf8") !== "old") throw Error("premature publish");
    await file.close();
    if (await fs.readFile(path, "utf8") !== "更新") throw Error("publish");
    await fs.appendFile(path, "!");
    const [stat, bytes] = await Promise.all([fs.stat(path), fs.readFile(path)]);
    if (stat.size !== 7 || bytes.toString() !== "更新!") throw Error("read");
    const source = new Uint8Array([0, 65, 66, 0]);
    const writing = fs.writeFile(path, source.subarray(1,3));
    source[1] = 88;
    await writing;
    if (await fs.readFile(path, "utf8") !== "AB") throw Error("mutable input");
    const ctl = new AbortController();
    async function* chunks() {
        yield "not visible";
        await yieldNow();
        ctl.abort();
        yield "never";
    }
    try {
        await fs.writeFile(path, chunks(), {signal:ctl.signal});
        throw Error("not aborted");
    } catch (err: any) { if (err.code !== "ABORT_ERR") throw err; }
    if (await fs.readFile(path, "utf8") !== "AB") throw Error("lost original");
    await fs.unlink(path);
    try { await fs.readFile(path); throw Error("unlink"); }
    catch (err: any) { if (err.code !== "ENOENT") throw err; }
    console.log("storage-ok", dir);
}
check("/tmp").then(() => check("/sd")).catch(e => { console.log("storage-error", String(e)); throw e; });
