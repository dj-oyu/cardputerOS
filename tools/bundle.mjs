// Run on the device. Rollup parses the input graph without executing it.
import { rollup } from "./rollup.mjs";
import { readFile, writeFile } from "node:fs/promises";
import { dirname, resolve } from "node:path";

const [entry, dest] = process.argv.slice(2);
function sdJS(id) {
    if (!id.startsWith("/sd/") || !id.endsWith(".js") || id.includes("\\"))
        throw new Error("Expected /sd/*.js: " + id);
    return id;
}
if (!entry || !dest) throw new Error("Usage: node bundle.mjs /sd/main.js /sd/out.js");
const input = sdJS(resolve(entry)), output = sdJS(resolve(dest));
let sources = 0, bytes = 0;
const start = performance.now();
const graph = await rollup({
    input,
    external: id => id.startsWith("node:"),
    plugins: [{
        name: "cardputer-sd",
        resolveId(id, importer) {
            if (!importer) return input;
            if (!id.startsWith("./") && !id.startsWith("../") && !id.startsWith("/sd/"))
                throw new Error("Unsupported import: " + id);
            return sdJS(resolve(dirname(importer), id));
        },
        async load(id) {
            if (id.toLowerCase() === output.toLowerCase())
                throw new Error("Destination is a source module: " + id);
            const data = await readFile(sdJS(id));
            sources++;
            bytes += data.byteLength;
            return data.toString("utf8");
        }
    }]
});
try {
    const {output: chunks} = await graph.generate({format: "es", inlineDynamicImports: false});
    if (chunks.length !== 1 || chunks[0].type !== "chunk")
        throw new Error("Expected a single static module graph");
    const code = chunks[0].code;
    const size = Buffer.byteLength(code);
    if (size > 1048576) throw new Error("Bundle exceeds the 1 MiB module limit");
    await writeFile(output, code);
    console.log("bundle-ok", sources, bytes, size, Math.round((performance.now() - start) * 1000),
                Math.round(process.uptime() * 1e6), process.memoryUsage().peakRss);
} finally {
    await graph.close();
}
