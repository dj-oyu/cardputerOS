// Guest-only file broker. The request contains no host path or shell command.
import {readFileSync, readdirSync, writeFileSync} from "node:fs";

const q = JSON.parse(readFileSync("/sd/request.json", "utf8"));
if (!/^[A-Za-z][A-Za-z0-9_-]{0,23}$/.test(q.tree)) throw Error("Invalid tree");
const root = "/wt/" + q.tree;
function path(name) {
    if (!/^[A-Za-z][A-Za-z0-9_-]{0,31}\.(?:m?js|tsx?)$/.test(name) || name === "check.mjs")
        throw Error("Invalid source");
    return root + "/" + name;
}
function handle() {
    if (q.op === "seed") {
        for (const [name, source] of Object.entries(q.files))
            writeFileSync(path(name), source, {flag:"wx"});
    } else if (q.op === "edit") {
        const file = path(q.name);
        const current = readFileSync(file, "utf8");
        if (current !== q.before) throw Error("Stale source. Read the file again.");
        writeFileSync(file, q.after);
        return {text:readFileSync(file,"utf8")};
    } else if (q.op !== "view") throw Error("Unknown operation");
    const files = {};
    for (const name of readdirSync(root)) files[name] = readFileSync(path(name), "utf8");
    return {files};
}
let reply;
try { reply = handle(); } catch (error) { reply = {error:String(error)}; }
writeFileSync("/sd/reply.json", JSON.stringify({id:q.id,...reply}));
console.log("vfs-replied");
