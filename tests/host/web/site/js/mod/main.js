// The rest of modules.html, from inside.
const loaded = new Promise(done => addEventListener("load", done));
order.push("main");
let good = 0;
const bad = [];
const is = (what, a, b) => { const x = JSON.stringify(a), y = JSON.stringify(b); if (x === y) good++; else bad.push(`${what}: ${x}, not ${y}`); };
const fails = async (what, spec, name, options) => {
    try { await import(spec, options); bad.push(`${what}: loaded`); } catch (e) { is(what, e.name, name); }
};
const lib = await import("lib");
is("live binding", [lib.n, inline.up(), lib.n], [1, 2, 2]);
is("evaluated once", libs, 1);
is("one module for one address", [(await fromClassic) === lib, (await import("../../js/mod/lib.js")) === lib], [true, true]);
is("scope and prefix", inline.far, "far scoped /js/mod/inner/far.js");
is("json", inline.info, {name: "日本語", list: [1, 2]});
is("cycle", [inline.cycle.a, inline.cycle.b(), inline.cycle.seen()], ["a", "ba", "aba"]);
is("import.meta.url", [inline.url, new URL("x", import.meta.url).pathname], [document.baseURI, "/js/mod/x"]);
is("this", inline.self, "undefined");
is("top level await", (await import("late")).default, "late");
is("moved", (await import("/moved.js")).default, "/js/mod/inner/far.js");
is("import() in a handler", (await Function("return import('./js/mod/lib.js')")()) === lib, true);
await fails("bare name", "unknown", "TypeError");
await fails("left out by the map", "gone", "TypeError");
await fails("missing file", "./none.js", "TypeError");
await fails("the card", "file:///sd/web/x.js", "TypeError");
await fails("other attributes", "./info.json", "TypeError", {with: {type: "css"}});
const json = {with: {type: "json"}};
await fails("html as a module", "/second.html", "TypeError");
await fails("json as a module", "./info.json", "TypeError");
if (globalThis.elsewhere) {
    await fails("json of another site", elsewhere + "/js/mod/info.json", "TypeError", json);
    await fails("module of another site", elsewhere + "/js/mod/lib.js", "TypeError");
    await fails("led to another site", "/away.js", "TypeError");
    await fails("shared with others", elsewhere + "/for-example.js", "TypeError");
    is("shared with all", (await import(elsewhere + "/for-all.json", json)).default, {open: true});
    is("shared with this site", (await import(elsewhere + "/for-you.js")).default, location.origin);
    is("a handled error", await import("data:text/javascript,1").catch(e => e.name), "TypeError");
}
try { await import("./throws.js"); } catch (e) { is("import() of one that throws", e.message, "handled"); }
await loaded;
is("order", order, ["classic", "classic 2", "inline", "defer true", "main", "missing", "needs missing", "async"]);
is("errors", errors.map(e => /expecting|SyntaxError/.test(e) ? "syntax" : /thrown/.test(e) ? "thrown" : e), ["syntax", "thrown", "syntax"]);
is("supports", [HTMLScriptElement.supports("module"), "noModule" in HTMLScriptElement.prototype], [true, true]);
const s = document.createElement("script");
s.type = "module"; s.textContent = "import lib from 'late'; globalThis.added = lib"; document.body.append(s);
const css = document.createElement("link");
css.rel = "stylesheet"; css.href = "/css/none.css";
await new Promise(done => { css.onload = css.onerror = done; document.head.append(css); });
await new Promise(done => setTimeout(done, 80));
is("added later", globalThis.added, "late");
document.querySelector("#result").textContent = bad.length ? bad.join("; ") : "all modules good";
for (const b of bad) console.log("BAD", b);
console.log(`modules: ${good} good, ${bad.length} bad`);
