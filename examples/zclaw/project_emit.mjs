// Keep relative ES module imports intact. Only write newly emitted modules.
import {mkdirSync, readFileSync, writeFileSync} from "node:fs";

const files = JSON.parse(readFileSync("/sd/modules.json", "utf8"));
mkdirSync("/sd/out");
for (const [name, body] of Object.entries(files)) {
    if (!/^[A-Za-z][A-Za-z0-9_-]{0,31}\.js$/.test(name) || typeof body !== "string")
        throw Error("Invalid compiler output");
    writeFileSync("/sd/out/" + name, body, {flag:"wx"});
    console.log("emitted", name);
}
console.log("modules-ready");
