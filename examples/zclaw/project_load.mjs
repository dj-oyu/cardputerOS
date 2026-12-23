import {readFileSync, writeFileSync} from "node:fs";

const files = JSON.parse(readFileSync("/sd/sources.json", "utf8"));
for (const [name, source] of Object.entries(files)) {
    if (!/^[A-Za-z][A-Za-z0-9_-]{0,31}\.m?js$/.test(name)) throw Error("Invalid file");
    writeFileSync("/wt/radio/" + name, source, {flag:"wx"});
}
console.log("sources-ready");
