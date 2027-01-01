// Native recursion must end in an exception, not in the guard below the 1 MB
// thread stack (lib/oxide/lib.rs). Every shape re-enters the VM from Rust.
// It runs as a command, as a background job and as an app (shell.py).
import fs from "node:fs/promises";

const show = (e) => String(e?.name);
const shapes = {
    map: () => { const f = () => [1].map(f); return f(); },
    sort: () => { const f = () => [2, 1].sort(f); return f(); },
    replace: () => { const f = () => "a".replace(/a/, f); return f(); },
    apply: () => { const f = () => Reflect.apply(f, null, []); return f(); },
    construct: () => { const F = function () { Reflect.construct(F, []); }; return new F(); },
    getter: () => { const o = { get x() { return this.x; } }; return o.x; },
    convert: () => { const o = { toString: () => `${o}` }; return `${o}`; },
    proxy: () => { const p = new Proxy({}, { get: (_, k) => p[k] }); return p.x; },
    json: () => { const o = { toJSON: () => JSON.stringify(o) }; return JSON.stringify(o); },
    iterate: () => { const o = { [Symbol.iterator]: () => [...o] }; return [...o]; },
    // The compiler starts at every depth and has a stack limit of its own.
    compile: () => {
        const nested = "(".repeat(20000) + "1" + ")".repeat(20000);
        let errors = 0;
        const f = () => {
            try { (0, eval)(nested); } catch { errors++; }
            return [1].map(f);
        };
        try { return f(); } finally { if (!errors) throw Error("deep source compiled"); }
    },
};
const failed = [];
for (const [name, run] of Object.entries(shapes)) {
    let got = "no exception";
    try { run(); } catch (e) { got = show(e); }
    if (got !== "InternalError" && got !== "RangeError") failed.push(`${name}: ${got}`);
}
const result = failed.length ? "stack-failed " + failed.join(", ") : `stack-ok ${Object.keys(shapes).length}`;
console.log(result);
await fs.writeFile("/sd/stack.txt", result);

export default function App() { return null; }
