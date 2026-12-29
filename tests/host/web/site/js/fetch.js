// fetch() and XMLHttpRequest; what needs answers of its own is in tests/integration/test_web.py.
let good = 0;
const bad = [];
const is = (what, a, b) => { const x = JSON.stringify(a), y = JSON.stringify(b); if (x === y) good++; else bad.push(`${what}: ${x}, not ${y}`); };
const fails = async (what, name, ...ask) => {
    try { const r = await fetch(...ask); bad.push(`${what}: answered ${r.status} ${await r.text()}`); } catch (e) { is(what, e.name, name); }
};
const r = await fetch("js/mod/info.json"), again = r.clone();
is("json", [r.ok, r.status, r.type, r.redirected, r.url === new URL("js/mod/info.json", document.baseURI).href, await r.json(), r.bodyUsed],
    [true, 200, "basic", false, true, {name: "日本語", list: [1, 2]}, true]);
is("clone", (await again.text()).length > 10, true);
is("headers", [/json/.test(r.headers.get("Content-Type")), r.headers.get("x-none")], [true, null]);
is("bytes", new Uint8Array(await (await fetch(new Request("js/mod/info.json"))).arrayBuffer())[0], 123);
const blob = await (await fetch("js/mod/info.json")).blob();
is("blob", [/json/.test(blob.type), blob.size > 10, await new Blob(["a", new Uint8Array([98])]).text()], [true, true, "ab"]);
const none = await fetch("js/none.js");
is("404", [none.ok, none.status], [false, 404]);
const head = await fetch("js/mod/info.json", {method: "HEAD"});
is("HEAD", [head.status, await head.text()], [200, ""]);
await fails("the card", "TypeError", "file:///sd/web/note.txt");
is("POST", (await fetch("js/mod/info.json", {method: "POST", body: "x"})).ok, false);          // the server has none
await fails("a header no page may set", "TypeError", "js/mod/info.json", {headers: {Cookie: "a=b"}});
await fails("stopped before", "AbortError", "js/mod/info.json", {signal: AbortSignal.abort()});
const stop = new AbortController();
const stopping = fails("stopped", "AbortError", "js/mod/info.json", {signal: stop.signal});
stop.abort();
await stopping;
if (elsewhere) {
    is("own header", await (await fetch("/echo", {headers: {"X-Mine": "1"}})).json(), {mine: "1", cookie: null, origin: null, referer: document.URL});
    const cookie = await fetch("/cookie");
    is("cookies", [cookie.headers.get("set-cookie"), cookie.headers.get("x-other"), document.cookie, (await (await fetch("/echo")).json()).cookie], [null, "seen", "id=1", "id=1"]);
    const all = await fetch(elsewhere + "/for-all.json");
    is("shared", [all.type, await all.json(), all.headers.get("server"), /json/.test(all.headers.get("content-type"))], ["cors", {open: true}, null, true]);
    is("exposed", [...(await fetch(elsewhere + "/exposed")).headers.keys()].sort(), ["content-length", "content-type", "x-shown"]);
    await fails("not shared", "TypeError", elsewhere + "/js/mod/info.json");
    await fails("shared with others", "TypeError", elsewhere + "/for-example.js");
    await fails("led to another site", "TypeError", "/away.js");
    await fails("same-origin", "TypeError", elsewhere + "/for-all.json", {mode: "same-origin"});
    await fails("own header to another site", "TypeError", elsewhere + "/for-all.json", {headers: {"X-Mine": "1"}});
    is("own header, led on", (await fetch("/moved.js", {headers: {"X-Mine": "1"}})).redirected, true);
    const moved = await fetch("/moved.js");
    is("moved", [moved.redirected, new URL(moved.url).pathname], [true, "/js/mod/moved/x.js"]);
}
const ask = (url, set = {}, method = "GET") => new Promise(done => {
    const x = new XMLHttpRequest(), seen = [];
    x.onreadystatechange = () => seen.push(x.readyState);
    x.open(method, url);
    Object.assign(x, set);
    for (const type of ["load", "error", "abort"]) x.addEventListener(type, e => done([type, x, seen, e.target === x]));
    x.send();
});
const [type, x, states, self] = await ask("js/mod/info.json");
is("XMLHttpRequest", [type, states, self, x.status, JSON.parse(x.responseText).list, /json/.test(x.getResponseHeader("content-type"))],
    ["load", [1, 2, 3, 4], true, 200, [1, 2], true]);
is("its json", (await ask("js/mod/info.json", {responseType: "json"}))[1].response.list, [1, 2]);
is("its 404", (await ask("js/none.js")).slice(0, 2).map(v => v.status ?? v), ["load", 404]);
is("its refusal", (await ask("file:///sd/web/note.txt")).slice(0, 2).map(v => v.status ?? v), ["error", 0]);
document.querySelector("#result").textContent = bad.length ? bad.join("; ") : "all answers good";
for (const b of bad) console.log("BAD", b);
console.log(`fetch: ${good} good, ${bad.length} bad`);
