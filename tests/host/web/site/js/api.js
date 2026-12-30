// Checks of lib/web/page.js, run as a page script (api.html); one log line says how it went.
let good = 0;
const bad = [];
const is = (what, got, want) => { if (JSON.stringify(got) === JSON.stringify(want)) good++; else bad.push(`${what}: ${JSON.stringify(got)}`); };
const throws = (what, fn, name) => { try { fn(); bad.push(`${what}: no error`); } catch (e) { is(what, e.name, name); } };
const $ = s => document.querySelector(s), box = $("#box");
is("same object", $("#box") === document.getElementById("box"), true);
is("names", [box.tagName, box.nodeType, box.firstChild.nodeName], ["DIV", 1, "#text"]);
is("text", box.textContent, "one two three");
is("children", box.children.map(e => e.id), ["a", "b"]);
is("query all", [...document.querySelectorAll("#box > *")].length, 2);
throws("bad selector", () => $("[["), "SyntaxError");
throws("cycle", () => $("#a").appendChild(box), "HierarchyRequestError");
throws("not a child", () => $("#a").removeChild($("#b")), "NotFoundError");
box.insertBefore(document.createElement("hr"), $("#b"));
is("insertBefore", box.children.map(e => e.localName), ["i", "hr", "b"]);
$("#a").after("text", document.createElement("em"));
is("after", box.innerHTML, 'one <i id="a">two</i>text<em></em> <hr><b id="b">three</b>');
$("hr").remove(); $("em").replaceWith("!");
is("remove", box.textContent, "one twotext! three");
box.innerHTML = "<p>new</p><script>bad.push('script of innerHTML ran')</scr" + "ipt>";
is("innerHTML", box.firstChild.outerHTML, "<p>new</p>");
box.insertAdjacentHTML("beforeend", "<u>x</u>");
is("adjacent", box.lastChild.localName, "u");
is("clone", box.cloneNode(true).querySelector("u").textContent, "x");
box.className = "p q"; box.classList.add("r"); box.classList.remove("p");
is("classList", [box.className, box.classList.contains("q"), box.classList.toggle("q"), box.matches(".r")], ["q r", true, false, true]);
box.style.backgroundColor = "rgb(1, 2, 3)"; box.style.setProperty("width", "50px");
is("style", [box.getAttribute("style"), box.style.width], ["background-color: rgb(1, 2, 3); width: 50px;", "50px"]);
is("computed", [getComputedStyle(box).backgroundColor, box.offsetWidth], ["rgb(1, 2, 3)", 50]);
box.style.width = ""; is("style removed", box.style.cssText, "background-color: rgb(1, 2, 3);");
box.dataset.someThing = 5;
is("dataset", [box.getAttribute("data-some-thing"), box.dataset.someThing, Object.keys(box.dataset)], ["5", "5", ["someThing"]]);
const order = [];
const note = name => e => order.push(name + e.eventPhase);
box.innerHTML = "<s><q>x</q></s>";
document.body.addEventListener("ping", note("body")); box.addEventListener("ping", note("capture"), true);
$("s").addEventListener("ping", note("s"), {once: true}); $("q").addEventListener("ping", note("q"));
$("q").dispatchEvent(new CustomEvent("ping", {bubbles: true, detail: 7}));
$("s").addEventListener("ping", e => e.stopPropagation());
$("q").dispatchEvent(new Event("ping", {bubbles: true}));
is("event order", order, ["capture1", "q2", "s3", "body3", "capture1", "q2"]);
let clicks = 0;
$("q").onclick = () => clicks++; $("q").click(); $("q").onclick = null; $("q").click();
is("onclick", clicks, 1);
is("cancel", $("q").dispatchEvent(new Event("x", {cancelable: true})), true);
is("url", [new URL("../b?c=1#d", "http://h.test/x/y").href, new URLSearchParams("a=1&b=2").get("b")], ["http://h.test/b?c=1#d", "2"]);
is("location", [location.pathname, location.href === document.URL], ["/api.html", true]);
is("base", $("#rel").href, location.origin + "/second.html");
document.title = "API"; is("title", document.title, "API");
is("japanese", ($("s").textContent = "日本語 é 😀", $("s").textContent), "日本語 é 😀");
is("no way out", ["process", "require", "std", "os", "__nodeFS", "__oxideExit", "__webCrypto", "__textCodecs", "__webTransport", "__czCollectBytes", "__czFileBlob", "Buffer", "host", "module"].filter(k => k in globalThis), []);
is("text codecs", [[...new TextEncoder().encode("é😀")], new TextDecoder().decode(new Uint8Array([0xef, 0xbb, 0xbf, 0xe6, 0x97, 0xa5])),
    new TextEncoder().encodeInto("a日b", new Uint8Array(4)), new TextDecoder().decode(new Uint8Array([97, 255]))],
    [[195, 169, 240, 159, 152, 128], "日", {read: 2, written: 4}, "a\ufffd"]);
const halves = new TextDecoder();
is("a character in two pieces", halves.decode(new Uint8Array([0xe6, 0x97]), {stream: true}) + halves.decode(new Uint8Array([0xa5])), "日");
let fatal = "none"; try { new TextDecoder("utf-8", {fatal: true}).decode(new Uint8Array([255])); } catch (e) { fatal = e.name; } is("fatal", fatal, "TypeError");
const dice = crypto.getRandomValues(new Uint8Array(600));
is("random", [new Set(dice).size > 100, dice.subarray(590).some(Boolean), /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/.test(crypto.randomUUID())], [true, true, true]);
let hash = "", hashless = "";
crypto.subtle.digest("SHA-256", new TextEncoder().encode("abc")).then(b => { hash = new Uint8Array(b).toHex().slice(0, 16); });
crypto.subtle.digest("MD5", new Uint8Array(1)).catch(e => { hashless = e.name; });
const stop = new AbortController(), stopped = [];
stop.signal.addEventListener("abort", e => stopped.push(e.type, e instanceof Event));
addEventListener("stoppable", () => stopped.push("heard"), {signal: stop.signal});
dispatchEvent(new Event("stoppable")); stop.abort(); dispatchEvent(new Event("stoppable"));
is("abort", [stopped, stop.signal.aborted, stop.signal.reason.name, stop.signal instanceof EventTarget], [["heard", "abort", true], true, "AbortError", true]);
let late = "waiting"; AbortSignal.timeout(20).addEventListener("abort", e => { late = e.target.reason.name; });
const round = {when: new Date(5), map: new Map([[1, {a: 2}]])}; round.self = round;
const copy = structuredClone(round);
is("structuredClone", [copy !== round, copy.self === copy, copy.when.getTime(), copy.map.get(1).a], [true, true, 5, 2]);
is("classes", [document.createElement("input") instanceof HTMLInputElement, document.createElementNS("http://www.w3.org/2000/svg", "path") instanceof SVGElement,
    document.createElement("div") instanceof SVGElement, new Image(3).getAttribute("width")], [true, true, false, "3"]);
const life = [];
box.insertAdjacentHTML("beforeend", "<x-early size=1>in the page</x-early>");
class Early extends HTMLElement {
    static observedAttributes = ["size"];
    #own = 1;
    constructor() { super(); life.push("made " + this.#own + this.textContent.length); }
    connectedCallback() { life.push("in"); }
    disconnectedCallback() { life.push("out"); }
    attributeChangedCallback(name, old, now) { life.push(`${name} ${old} ${now}`); }
}
customElements.define("x-early", Early);
const early1 = box.querySelector("x-early");
early1.setAttribute("size", 2); early1.setAttribute("other", 2); early1.remove();
is("an element of the page's own", [[...life], early1 instanceof Early, new Early().localName, document.createElement("x-early") instanceof Early],
    [["made 111", "size null 1", "in", "size 1 2", "out"], true, "x-early", true]);
const seen = [];
new MutationObserver(all => { for (const r of all) seen.push([r.type, r.attributeName, r.oldValue, r.addedNodes.length, r.removedNodes.length]); })
    .observe(box, {childList: true, subtree: true, attributeOldValue: true});
{
    const i = document.createElement("i"); i.title = "not seen";
    box.append(i); i.setAttribute("title", "b"); i.setAttribute("title", "c"); i.remove();
}
const sizes = [];
new ResizeObserver(all => sizes.push(all[0].contentRect.width > 0)).observe(document.body);
new IntersectionObserver(all => sizes.push(all[0].isIntersecting)).observe(document.body);
is("namespaces", [document.body.namespaceURI, document.createElementNS("http://www.w3.org/2000/svg", "g").namespaceURI].map(u => u.slice(-5)), ["xhtml", "0/svg"]);
const inner = document.createElement("div").attachShadow({mode: "open"}); inner.innerHTML = "<b>b</b><slot></slot>";
is("shadow root", [inner.host.shadowRoot === inner, inner.querySelector("b").textContent, inner instanceof ShadowRoot], [true, "b", true]);
const tagged = Symbol("s"); box.style[tagged] = 1;
is("style with a symbol, baseURI, base64", [box.style[tagged], box.baseURI === document.baseURI, btoa("\xffa"), atob("/2E=")], [1, true, "/2E=", "\xffa"]);
is("canvas", [typeof document.createElement("canvas").getContext("2d").fillRect, document.createElement("canvas").getContext("webgl") instanceof WebGLRenderingContext, document.createElement("canvas").getContext("webgl2") instanceof WebGL2RenderingContext, document.createElement("canvas").getContext("webgpu")], ["function", true, true, null]);
is("document.fonts", [document.fonts.status, typeof document.fonts.ready.then, document.fonts.check("12px serif")], ["loaded", "function", true]);
let port = ""; const pipe = new MessageChannel(); pipe.port1.onmessage = e => { port += e.data.a; }; pipe.port2.postMessage({a: 7});
is("events", [new KeyboardEvent("keydown", {key: "a"}).key, new ErrorEvent("x") instanceof Event, KeyboardEvent.name], ["a", true, "KeyboardEvent"]);
is("nothing missing", "self window parent top frames origin isSecureContext pageYOffset location history screen navigator CSS atob btoa structuredClone performance Blob FormData Headers fetch XMLHttpRequest sessionStorage devicePixelRatio innerWidth outerHeight getSelection reportError WeakRef"
    .split(" ").filter(k => !(k in globalThis)), []);
localStorage.setItem("k", 1); is("storage", [localStorage.getItem("k"), localStorage.getItem("no")], ["1", null]);
is("function", Function("a", "return a + 1")(1), 2);
const s = document.createElement("script"); s.textContent = "globalThis.late = 5"; document.body.append(s);
const early = [];
setTimeout(() => early.push("20"), 20); setTimeout(v => early.push(v), 5, "5"); clearTimeout(setTimeout(() => early.push("never"), 1));
queueMicrotask(() => early.push("micro"));
setTimeout(() => {
    is("MutationObserver", seen, [["childList", null, null, 1, 0], ["attributes", "title", "not seen", 0, 0], ["attributes", "title", "b", 0, 0], ["childList", null, null, 0, 1]]);
    is("message port", port, "7");
    is("size and place", sizes, [true, true]);
    is("digest", [hash, hashless], ["ba7816bf8f01cfea", "NotSupportedError"]);
    is("AbortSignal.timeout", late, "TimeoutError");
    is("script added later", globalThis.late, 5);
    is("timer order", early, ["micro", "5", "20"]);
    $("#result").textContent = bad.length ? bad.join("; ") : "all good";
    console.log(`checks: ${good} good, ${bad.length} bad`);
    for (const b of bad) console.log("BAD", b);
    const n = 2000, t = performance.now();
    for (let i = 0; i < n; i++) box.getAttribute("class");
    console.log(`getAttribute: ${Math.round((performance.now() - t) * 1000 / n)} us`);
}, 60);
