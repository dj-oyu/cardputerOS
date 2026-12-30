// More of what a page's scripts look for: ranges and tree walkers, other documents, streams, observers and small APIs.
// page.js calls this with its own classes and hooks.  What a page may never use is made at the first use (lazy).
(env => {
"use strict";
const {host, id, computed, boxed, refuse, define, guarded, wrap, adopt, make, more, parsed, scripts, select, watchers, events, listeners, classes, plain,
       handlerProperties, start, ready, MessagePort} = env;
const CLONE = 16, NOW = 101, SCROLL = 106;       // page.js
const CSS_TEST = 160, MEDIA = 161, DOCTYPE = 163, BOX = 165, EDITS = 166, WATCH = 167,    // js.c, blood/apis.blood
      SOURCE = 168;                // page.rs
const {Node, Element, HTMLElement, SVGElement, CharacterData, Text, Document, DocumentFragment, ShadowRoot, EventTarget, Event} = classes;
const now = () => host(NOW), width = () => host(108, 0), height = () => host(108, 1);
const HTML_NS = "http://www.w3.org/1999/xhtml", SVG_NS = "http://www.w3.org/2000/svg";
const getter = (proto, name, get, set) => Object.defineProperty(proto, name, {configurable: true, enumerable: true, get, set});
const methods = (proto, all) => { for (const k in all) Object.defineProperty(proto, k, {value: all[k], configurable: true, writable: true, enumerable: true}); };
// A part of the built-in scripts that is compiled only now.
const compile = eval;
const part = n => compile(host(SOURCE, n));
// Names of `into` that make() answers, which runs when one of them is really used: `typeof` alone finds a function here.
const real = Symbol("real");
const stand = {
    get: (t, k) => t[real]()[k],
    set: (t, k, v) => Reflect.set(t[real](), k, v),
    has: (t, k) => k in t[real](),
    deleteProperty: (t, k) => Reflect.deleteProperty(t[real](), k),
    defineProperty: (t, k, d) => Reflect.defineProperty(t[real](), k, d),
    getPrototypeOf: t => Object.getPrototypeOf(t[real]()),
    apply: (t, self, a) => Reflect.apply(t[real](), self, a),
    construct: (t, a, target) => { const C = t[real](); return Reflect.construct(C, a, target === C[real] ? C : target); },
};
function lazy(names, make, into = globalThis) {
    let made;
    const proxies = {}, all = () => {
        if (!made) {
            made = make();
            for (const k in proxies) {
                const C = made[k];
                Object.defineProperty(C, real, {value: proxies[k]});
                if (Object.hasOwn(C.prototype ?? {}, "constructor")) C.prototype.constructor = proxies[k];
            }
        }
        return made;
    };
    for (const name of names.split(" ")) {
        const t = function () {};
        t[real] = () => all()[name];
        Object.defineProperty(into, name, {value: proxies[name] = new Proxy(t, stand), writable: true, configurable: true});
    }
    return all;
}

// ---- nodes ----
const isText = n => n.nodeType === 3 || n.nodeType === 4, isData = n => n instanceof CharacterData;
const rootOf = n => { for (let p; (p = n.parentNode);) n = p; return n; };
const indexOf = n => { let i = 0; while ((n = n.previousSibling)) i++; return i; };
const lengthOf = n => { if (isData(n)) return n.length; let i = 0; for (let c = n.firstChild; c; c = c.nextSibling) i++; return i; };
const childIn = (parent, n) => { while (n && n.parentNode !== parent) n = n.parentNode; return n; };
const chain = n => { const out = []; for (; n; n = n.parentNode) out.push(n); return out.reverse(); };
const following = (n, top) => { while (n && n !== top) { if (n.nextSibling) return n.nextSibling; n = n.parentNode; } return null; };
const next = (n, top) => n.firstChild ?? following(n, top);
const same = (a, b) => a.nodeType === b.nodeType && a.nodeName === b.nodeName && (isData(a) ? a.data === b.data : a.nodeType !== 1 || (() => {
    const names = a.getAttributeNames();
    return a.namespaceURI === b.namespaceURI && names.length === b.getAttributeNames().length && names.every(k => a.getAttribute(k) === b.getAttribute(k));
})());
const kinds = {ELEMENT_NODE: 1, ATTRIBUTE_NODE: 2, TEXT_NODE: 3, CDATA_SECTION_NODE: 4, PROCESSING_INSTRUCTION_NODE: 7, COMMENT_NODE: 8, DOCUMENT_NODE: 9,
               DOCUMENT_TYPE_NODE: 10, DOCUMENT_FRAGMENT_NODE: 11, DOCUMENT_POSITION_DISCONNECTED: 1, DOCUMENT_POSITION_PRECEDING: 2,
               DOCUMENT_POSITION_FOLLOWING: 4, DOCUMENT_POSITION_CONTAINS: 8, DOCUMENT_POSITION_CONTAINED_BY: 16, DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC: 32};
Object.assign(Node, kinds);
Object.assign(Node.prototype, kinds);
methods(Node.prototype, {
    compareDocumentPosition(o) {
        if (!(o instanceof Node)) throw new TypeError("not a Node");
        if (o === this) return 0;
        const a = chain(this), b = chain(o);
        if (a[0] !== b[0]) return 33 | (a[0][id] < b[0][id] ? 4 : 2);
        let i = 0;
        while (a[i] && a[i] === b[i]) i++;
        if (!a[i]) return 20;
        if (!b[i]) return 10;
        for (let n = a[i]; n; n = n.nextSibling) if (n === b[i]) return 4;
        return 2;
    },
    isEqualNode(o) {
        if (!(o instanceof Node)) return false;
        let a = this, b = o;
        for (;;) {
            if (!same(a, b)) return false;
            let x = a.firstChild, y = b.firstChild;
            if (!x !== !y) return false;
            while (!x) {
                if (a === this) return true;
                x = a.nextSibling;
                y = b.nextSibling;
                if (!x !== !y) return false;
                if (!x) { a = a.parentNode; b = b.parentNode; }
            }
            a = x;
            b = y;
        }
    },
    normalize() {
        for (let n = next(this, this); n;) {
            if (n.nodeType !== 3) { n = next(n, this); continue; }
            for (let s; (s = n.nextSibling)?.nodeType === 3;) {
                const at = n.length;
                if (s.length) n.appendData(s.data);
                keeper?.merged(s, n, at);
                s.remove();
            }
            const empty = !n.length && n;
            n = following(n, this);
            if (empty) empty.remove();
        }
    },
    getRootNode(options) {
        const n = rootOf(this);
        return options?.composed && n instanceof ShadowRoot ? n.host.getRootNode(options) : n;
    },
});
// The renderer changes the text as a whole; ranges in it want to know where.
const change = (n, at, count, text) => {
    const old = n.data;
    at = at >>> 0;
    if (at > old.length) refuse("Beyond the end of the text", "IndexSizeError");
    count = Math.min(count >>> 0, old.length - at);
    if (keeper) keeper.piece = {at, count, added: text.length};
    n.data = old.slice(0, at) + text + old.slice(at + count);
    if (keeper) keeper.piece = null;
};
methods(CharacterData.prototype, {
    substringData(at, count) {
        const s = this.data;
        if ((at >>>= 0) > s.length) refuse("Beyond the end of the text", "IndexSizeError");
        return s.substr(at, count >>> 0);
    },
    appendData(s) { change(this, this.length, 0, String(s)); },
    insertData(at, s) { change(this, at, 0, String(s)); },
    deleteData(at, count) { change(this, at, count, ""); },
    replaceData(at, count, s) { change(this, at, count, String(s)); },
});
methods(Text.prototype, {
    splitText(at) {
        const rest = new Text(this.substringData(at, 0xffffffff)), parent = this.parentNode;
        at >>>= 0;
        if (parent) { parent.insertBefore(rest, this.nextSibling); keeper?.split(this, rest, at); }
        change(this, at, 0xffffffff, "");
        return rest;
    },
});
getter(Text.prototype, "wholeText", function () {
    let n = this, out = "";
    while (n.previousSibling?.nodeType === 3) n = n.previousSibling;
    for (; n?.nodeType === 3; n = n.nextSibling) out += n.data;
    return out;
});
const attribute = (e, name) => {
    const value = e.getAttribute(name);
    const xlink = name.startsWith("xlink:") ? "http://www.w3.org/1999/xlink" : null;
    return {name, value, nodeName: name, nodeValue: value, nodeType: 2, localName: xlink ? name.slice(6) : name, prefix: xlink ? "xlink" : null,
            namespaceURI: xlink, ownerElement: e, specified: true};
};
// Attributes have no namespaces in the renderer: the name with its prefix is all there is.
const qualified = (e, ns, name) => ns && !String(name).includes(":") ? e.getAttributeNames().find(k => k.endsWith(":" + name)) ?? String(name) : String(name);
methods(Element.prototype, {
    hasAttributes() { return this.getAttributeNames().length > 0; },
    getAttributeNode(name) { return this.hasAttribute(name) ? attribute(this, this instanceof SVGElement ? String(name) : String(name).toLowerCase()) : null; },
    getAttributeNS(ns, name) { return this.getAttribute(qualified(this, ns, name)); },
    hasAttributeNS(ns, name) { return this.hasAttribute(qualified(this, ns, name)); },
    setAttributeNS(ns, name, value) { this.setAttribute(name, value); },
    removeAttributeNS(ns, name) { this.removeAttribute(qualified(this, ns, name)); },
    webkitMatchesSelector(s) { return this.matches(s); },
    getClientRects() { const r = this.getBoundingClientRect(); return rects(boxed(this) ? [r] : []); },
    insertAdjacentElement(where, n) {
        if (!(n instanceof Element)) throw new TypeError("not an Element");
        return beside(this, where, n);
    },
    insertAdjacentText(where, text) { beside(this, where, make(3, String(text))); },
    insertAdjacentHTML(where, markup) {
        const inside = /^(afterbegin|beforeend)$/i.test(where), at = inside ? this : this.parentNode;
        if (/^(beforebegin|afterend)$/i.test(where) && (!at || at.nodeType === 9)) refuse("There is no element around it", "NoModificationAllowedError");
        beside(this, where, parsed(at?.nodeType === 1 ? at : this, markup));
    },
});
function beside(e, where, n) {
    where = String(where).toLowerCase();
    const outside = where === "beforebegin" || where === "afterend";
    if (!outside && where !== "afterbegin" && where !== "beforeend") refuse("Not a place", "SyntaxError");
    const parent = outside ? e.parentNode : e;
    if (!parent) return null;
    parent.insertBefore(n, where === "beforebegin" ? e : where === "afterend" ? e.nextSibling : where === "afterbegin" ? e.firstChild : null);
    return n;
}
getter(Element.prototype, "attributes", function () {
    const all = this.getAttributeNames().map(name => attribute(this, name));
    methods(all, {item: i => all[i] ?? null, getNamedItem: name => all.find(a => a.name === name) ?? null});
    for (const k of ["item", "getNamedItem"]) Object.defineProperty(all, k, {enumerable: false});
    return all;
});
for (const [name, side] of [["offsetTop", "top"], ["offsetLeft", "left"]])
    getter(HTMLElement.prototype, name, function () {
        const r = this.getBoundingClientRect(), p = this.offsetParent;
        return Math.round(r[side] - (p && p !== document.body ? p.getBoundingClientRect()[side] : side === "top" ? -scrollY : -scrollX));
    });
getter(HTMLElement.prototype, "offsetParent", function () {
    if (this === document.body || !boxed(this) || computed(this, "position") === "fixed") return null;
    for (let e = this.parentElement; e; e = e.parentElement)
        if (e === document.body || computed(e, "position") !== "static" || /^(td|th|table)$/.test(e.localName)) return e;
    return null;
});
for (const name of ["clientTop", "clientLeft"])
    getter(Element.prototype, name, function () { return Math.round(parseFloat(computed(this, name === "clientTop" ? "border-top-width" : "border-left-width")) || 0); });
// Only the page itself, as far as scripts are told: a reader may also move boxes on it sideways (blood/slides.blood).
const whole = e => e === document.documentElement || e === document.scrollingElement;
getter(Element.prototype, "scrollTop", function () { return whole(this) ? scrollY : 0; }, function (v) { if (whole(this)) host(SCROLL, Math.max(0, v | 0)); });
getter(Element.prototype, "scrollLeft", function () { return whole(this) ? scrollX : 0; }, function (v) { if (whole(this)) host(SCROLL, scrollY, Math.max(0, v | 0) + 1); });
getter(Element.prototype, "scrollWidth", function () { return whole(this) ? width() : this.clientWidth; });
getter(Element.prototype, "scrollHeight", function () { return whole(this) ? Math.max(height(), Math.round(this.getBoundingClientRect().height)) : this.clientHeight; });
class DOMRectReadOnly {
    #v;
    constructor(x = 0, y = 0, width = 0, height = 0) { this.#v = [+x, +y, +width, +height]; }
    static fromRect(r = {}) { return new this(r.x, r.y, r.width, r.height); }
    get x() { return this.#v[0]; }
    get y() { return this.#v[1]; }
    get width() { return this.#v[2]; }
    get height() { return this.#v[3]; }
    get left() { return Math.min(this.x, this.x + this.width); }
    get right() { return Math.max(this.x, this.x + this.width); }
    get top() { return Math.min(this.y, this.y + this.height); }
    get bottom() { return Math.max(this.y, this.y + this.height); }
    toJSON() { const {x, y, width, height, top, right, bottom, left} = this; return {x, y, width, height, top, right, bottom, left}; }
    static put(r, i, v) { r.#v[i] = +v; }
}
const {put} = DOMRectReadOnly;
delete DOMRectReadOnly.put;
class DOMRect extends DOMRectReadOnly {}
["x", "y", "width", "height"].forEach((k, i) => getter(DOMRect.prototype, k, Object.getOwnPropertyDescriptor(DOMRectReadOnly.prototype, k).get, function (v) { put(this, i, v); }));
const rects = all => { all.item = i => all[i] ?? null; Object.defineProperty(all, "item", {enumerable: false}); return all; };

// ---- documents ----
class DocumentType extends Node {
    get name() { return host(DOCTYPE, this[id], 1) || "html"; }
    get publicId() { return ""; }
    get systemId() { return ""; }
}
more[10] = DocumentType;
class HTMLDocument extends Document {}
const owners = new WeakMap();                      // the nodes that another document has made, while they are nowhere
let others = false;
const ownerOf = n => {
    if (n.nodeType === 9) return null;
    if (!others) return document;
    const r = rootOf(n);
    return r.nodeType === 9 ? r : owners.get(r) ?? document;
};
// A document that is not shown: to the renderer it is a fragment.
function other(n, type = "text/html") {
    others = true;
    const d = adopt(n, HTMLDocument.prototype, 9), own = n => { owners.set(n, d); return n; };
    const fixed = {defaultView: null, location: null, currentScript: null, readyState: "complete", cookie: "", referrer: "", contentType: type, hidden: true, visibilityState: "hidden"};
    for (const k in fixed) getter(d, k, () => fixed[k], () => {});
    const made = {};
    for (const k of ["createTextNode", "createComment", "createDocumentFragment"]) made[k] = (...a) => own(Document.prototype[k].apply(d, a));
    made.createElement = name => own(Document.prototype.createElement.call(d, name));
    made.createElementNS = (ns, name) => own(Document.prototype.createElementNS.call(d, ns, name));
    made.importNode = (n, deep = false) => own(n.cloneNode(deep));
    made.cloneNode = deep => other(host(CLONE, d[id], deep ? 1 : 0) & 0xFFFFFF, type);
    made.hasFocus = () => false;
    for (const k in made) Object.defineProperty(d, k, {value: made[k], configurable: true, writable: true});
    return d;
}
const implementation = {
    createHTMLDocument(title) {
        const d = other(make(11, "")[id]), html = d.createElement("html"), head = d.createElement("head");
        d.append(implementation.createDocumentType("html"), html);
        html.append(head, d.createElement("body"));
        if (title !== undefined) { const t = d.createElement("title"); t.textContent = title; head.append(t); }
        return d;
    },
    createDocumentType(name) { return wrap(host(DOCTYPE, 0, 0, 0, String(name))); },
    createDocument() { refuse("There is no XML", "NotSupportedError"); },
    hasFeature: () => true,
};
getter(Node.prototype, "ownerDocument", function () { return ownerOf(this); });
getter(Document.prototype, "doctype", function () { for (let n = this.firstChild; n; n = n.nextSibling) if (n.nodeType === 10) return n; return null; });
getter(Document.prototype, "implementation", () => implementation);
getter(Document.prototype, "contentType", () => "text/html");
getter(Document.prototype, "scrollingElement", function () { return this.documentElement; });
getter(Document.prototype, "charset", () => "UTF-8");
getter(Document.prototype, "inputEncoding", () => "UTF-8");
methods(Document.prototype, {
    createRange() { return new (ranges().Range)(this); },
    createTreeWalker(root, show, filter) { return new (ranges().TreeWalker)(token, root, show, filter); },
    createNodeIterator(root, show, filter) { return new (ranges().NodeIterator)(token, root, show, filter); },
    getSelection() { return this === document ? selection() : null; },
    adoptNode(n) { if (n.nodeType === 9) refuse("A document stays", "NotSupportedError"); n.remove?.(); if (others) owners.set(n, this); return n; },
    elementsFromPoint(x, y) { const out = []; for (let e = this.elementFromPoint(x, y); e; e = e.parentElement) out.push(e); return out; },
    write(...v) { ranges().write(v.join("")); },
    writeln(...v) { ranges().write(v.join("") + "\n"); },
});

const token = Symbol();                            // `new TreeWalker()` is not for pages
const illegal = t => { if (t !== token) throw new TypeError("Illegal constructor"); };
// ---- ranges ----
// Ranges and node iterators hear of changes through the same list as MutationObserver.
const moved = Symbol("moved");
let keeper = null;
function keep(o) {
    if (!keeper) {
        const all = new Set();
        keeper = {
            all, piece: null,
            each(act) { for (const ref of all) { const o = ref.deref(); if (o) act(o); else all.delete(ref); } if (!all.size) watchers.delete(keeper); },
            see(target, kind, r) {
                if (kind === "attributes") return;
                keeper.each(o => {
                    if (o[moved]) { if (r.removedNodes?.length) o[moved](r.removedNodes, target, r.previousSibling, r.nextSibling); return; }
                    for (const b of o[bounds]) {
                        if (kind === "characterData") {
                            if (b.node !== target) continue;
                            const {at, count, added} = keeper.piece ?? {at: 0, count: Infinity, added: 0};
                            if (b.at > at) b.at = b.at <= at + count ? at : b.at + added - count;
                        } else if (r.removedNodes?.length) {
                            if (b.node === target) { if (r.removedNodes.includes(b.next)) b.next = r.nextSibling; }
                            else if (r.removedNodes.some(n => n.contains(b.node))) { b.node = target; b.next = r.nextSibling; b.at = 0; }
                        } else if (b.node === target && !isData(target) && b.next === (r.nextSibling ?? null) && r.addedNodes?.length) b.next = r.addedNodes[0];
                    }
                });
            },
            // `n` goes into the text before it, which had `at` characters.
            merged(n, into, at) { keeper.each(o => { for (const b of o[bounds] ?? []) if (b.node === n) { b.node = into; b.at += at; } }); },
            split(n, rest, at) { keeper.each(o => { for (const b of o[bounds] ?? []) if (b.node === n && b.at > at) { b.node = rest; b.at -= at; } else if (b.next === rest) b.next = rest.nextSibling; }); },
        };
    }
    if (keeper.all.size > 5000) keeper.each(() => {});
    keeper.all.add(new WeakRef(o));
    watchers.add(keeper);
}
const bounds = Symbol("bounds");
const ranges = lazy("DOMParser XMLSerializer TreeWalker NodeIterator Range StaticRange AbstractRange Selection", () => part(2)({
    host, id, refuse, make, parsed, keep, moved, bounds, token, illegal, other, atEnd(fn) { ending = fn; }, scripts, select, wrap, ownerOf, isText, isData, rootOf, indexOf, lengthOf, childIn, following, next, rects,
    HTML_NS, DOMRect, Node}));
let ending = null;
let selected = null;
const selection = () => selected ??= new (ranges().Selection)(token);
define("getSelection", selection);
// ---- style sheets: sheets.js ----
const css = lazy("StyleSheet CSSStyleSheet StyleSheetList CSSRuleList MediaList CSSRule CSSGroupingRule CSSConditionRule CSSStyleRule CSSMediaRule CSSSupportsRule " +
                 "CSSContainerRule CSSLayerBlockRule CSSLayerStatementRule CSSImportRule CSSNamespaceRule CSSKeyframesRule CSSKeyframeRule CSSFontFaceRule CSSPageRule " +
                 "CSSPropertyRule", () => part(4)(env));
getter(Document.prototype, "styleSheets", function () { return css().documentSheets(this); });
getter(Document.prototype, "adoptedStyleSheets", function () { return this === document ? css().adopted() : []; }, function (v) { if (this === document) css().adopt(v); });
for (const C of [plain.Style, env.HTMLLinkElement]) getter(C.prototype, "sheet", function () { return css().sheetOf(this); });
getter(plain.Style.prototype, "disabled", function () { return !!this.sheet?.disabled; }, function (v) { const s = this.sheet; if (s) s.disabled = v; });
getter(env.HTMLLinkElement.prototype, "disabled", function () { return this.hasAttribute("disabled"); }, function (v) { this.toggleAttribute("disabled", !!v); });

for (const C of [DOMRect, DOMRectReadOnly, DocumentType, HTMLDocument]) define(C.name, C);
define("NamedNodeMap", class NamedNodeMap { static [Symbol.hasInstance](v) { return Array.isArray(v); } });
define("DOMImplementation", class DOMImplementation { constructor() { illegal(); } });
Object.setPrototypeOf(implementation, DOMImplementation.prototype);
Object.setPrototypeOf(document, HTMLDocument.prototype);

// ---- streams: those of node (lib/node/sd/web-streams-polyfill.js) ----
let streaming = false;
lazy("ReadableStream ReadableStreamDefaultReader ReadableStreamBYOBReader ReadableStreamDefaultController ReadableByteStreamController ReadableStreamBYOBRequest " +
     "WritableStream WritableStreamDefaultWriter WritableStreamDefaultController TransformStream TransformStreamDefaultController ByteLengthQueuingStrategy " +
     "CountQueuingStrategy TextEncoderStream TextDecoderStream", () => {
    streaming = true;
    const all = part(1)();
    // What fetch.js asks a stream.
    Object.defineProperty(all.ReadableStream.prototype, Symbol.for("nodejs.stream.disturbed"), {get() { return this._disturbed; }});
    return all;
});

// ---- Intl: intl.js ----
{
    let made;
    const words = () => made ??= part(0)();
    const Intl = Object.defineProperty({}, Symbol.toStringTag, {value: "Intl", configurable: true});
    lazy("Collator DateTimeFormat ListFormat Locale NumberFormat PluralRules RelativeTimeFormat Segmenter getCanonicalLocales", () => words().Intl, Intl);
    define("Intl", Intl);
    const change = (proto, all) => { for (const k in all) Object.defineProperty(proto, k, {value: all[k], configurable: true, writable: true}); };
    change(Number.prototype, {toLocaleString(l, o) { return words().number(this.valueOf(), l, o); }});
    change(BigInt.prototype, {toLocaleString(l, o) { return words().number(this.valueOf(), l, o); }});
    change(Date.prototype, {
        toLocaleString(l, o) { return words().date(this.getTime(), l, o, "any", "all"); },
        toLocaleDateString(l, o) { return words().date(this.getTime(), l, o, "date", "date"); },
        toLocaleTimeString(l, o) { return words().date(this.getTime(), l, o, "time", "time"); },
    });
    change(String.prototype, {localeCompare(s, l, o) { return words().compare(this.valueOf(), s, l, o); }});
}

// ---- CSS and media queries: the renderer's own answers ----
define("CSS", {
    escape(s) {
        if (!arguments.length) throw new TypeError("Nothing to escape");
        s = String(s);
        if (s === "-") return "\\-";
        const code = c => `\\${c.charCodeAt(0).toString(16)} `;
        return s.replace(/\0/g, "\ufffd").replace(/^-?\d/, c => c.length > 1 ? "-" + code(c[1]) : code(c)).replace(/[\x01-\x1f\x7f]/g, code)
            .replace(/(\\[0-9a-f]+ )|[^\w\u0080-\uffff-]/g, (c, done) => done ?? "\\" + c);
    },
    supports(a, b) {
        if (!arguments.length) throw new TypeError("Nothing to ask for");
        a = String(a);
        if (arguments.length > 1) return host(CSS_TEST, 0, 1, 0, a.startsWith("--") ? a : a.toLowerCase(), String(b)) === 1;
        return host(CSS_TEST, 0, 0, 0, a) === 1 || (!/^\s*(\(|not\b|selector\()/i.test(a) && host(CSS_TEST, 0, 0, 0, `(${a})`) === 1);
    },
});
// Only the size of the window changes the answer of a query.  Those that someone listens to are asked again then.
const asked = new Map();
class MediaQueryList extends EventTarget {
    constructor(t, query) {
        illegal(t);
        super();
        Object.defineProperty(this, "media", {value: query, enumerable: true});
    }
    get matches() { return host(CSS_TEST, 0, 2, 0, this.media) === 1; }
    addEventListener(type, ...rest) { if (String(type) === "change" && !asked.has(this)) asked.set(this, this.matches); super.addEventListener(type, ...rest); }
    addListener(fn) { this.addEventListener("change", fn); }
    removeListener(fn) { this.removeEventListener("change", fn); }
}
handlerProperties(MediaQueryList.prototype, ["change"]);
{
    const {get, set} = Object.getOwnPropertyDescriptor(MediaQueryList.prototype, "onchange");
    Object.defineProperty(MediaQueryList.prototype, "onchange", {get, set(fn) { if (!asked.has(this)) asked.set(this, this.matches); set.call(this, fn); }, configurable: true, enumerable: true});
}
class MediaQueryListEvent extends Event {
    constructor(type, init = {}) { super(type, init); Object.assign(this, {media: String(init.media ?? ""), matches: !!init.matches}); }
}
define("MediaQueryListEvent", MediaQueryListEvent);
let viewport;
function resized() {
    globalThis.dispatchEvent(new Event("resize"));
    viewport?.dispatchEvent(new Event("resize"));
    for (const [list, was] of [...asked]) {
        const {matches, media} = list;
        if (matches === was) continue;
        asked.set(list, matches);
        list.dispatchEvent(new MediaQueryListEvent("change", {matches, media}));
    }
}
define("MediaQueryList", MediaQueryList);
define("matchMedia", function matchMedia(query) {
    if (!arguments.length) throw new TypeError("Nothing to ask for");
    const text = host(MEDIA, 0, 0, 0, String(query));
    return new MediaQueryList(token, typeof text === "string" ? text : "not all");
});

// ---- window.js: made at the first use ----
const rare = lazy("PerformanceEntry PerformanceMark PerformanceMeasure PerformanceObserver BroadcastChannel Notification PermissionStatus Animation KeyframeEffect " +
                  "ElementInternals CustomStateSet OffscreenCanvas ImageBitmap VisualViewport createImageBitmap", () => part(3)({...env, now, token}));
const later = (into, names, of) => { for (const k of names.split(" ")) Object.defineProperty(into, k, {value: (...a) => of()[k](...a), configurable: true, writable: true, enumerable: true}); };
class Performance extends EventTarget {
    timeOrigin = Date.now();
    timing = {navigationStart: this.timeOrigin};
    now() { return now() - start; }
    toJSON() { return {timeOrigin: this.timeOrigin}; }
}
later(Performance.prototype, "mark measure clearMarks clearMeasures getEntries getEntriesByType getEntriesByName", () => rare().timeline);
define("Performance", Performance);
define("performance", new Performance());
define("scheduler", {});
later(scheduler, "postTask yield", () => rare().scheduler);
Object.defineProperty(globalThis, "visualViewport", {configurable: true, enumerable: true, get: () => viewport ??= rare().visualViewport});
navigator.permissions = {};
later(navigator.permissions, "query", () => rare().permissions);
navigator.clipboard = {};
later(navigator.clipboard, "read readText write writeText", () => rare().clipboard);
screen.orientation = Object.assign(new EventTarget(), {type: "landscape-primary", angle: 0, unlock() {}, async lock() { refuse("The screen does not turn", "NotSupportedError"); }});
methods(Element.prototype, {animate(frames, options) { return rare().animate(this, frames, options); }, getAnimations(options) { return rare().running(this, options); }});
methods(Document.prototype, {getAnimations: () => rare().running(null)});
methods(HTMLElement.prototype, {attachInternals() { return rare().attachInternals(this); }});

// ---- structuredClone() and messages with things that move over ----
const clone = structuredClone;
function carried(value, list) {
    list = list === undefined || list === null ? [] : [...list];
    const ports = list.filter(v => v instanceof MessagePort), buffers = list.filter(v => v instanceof ArrayBuffer);
    const no = why => refuse(why, "DataCloneError");
    if (ports.length + buffers.length < list.length) no("Something in the list cannot be transferred");
    if (new Set(list).size < list.length) no("Something is in the list twice");
    if (buffers.some(b => b.detached)) no("The buffer is gone already");
    const fixed = v => { if (v instanceof Node || (v instanceof MessagePort && !ports.includes(v)) || v === globalThis) no("It cannot be cloned"); return v instanceof MessagePort; };
    let copy;
    if (fixed(value)) copy = value;
    else {
        // Ports are found in the value itself, not deeper.
        const flat = typeof value === "object" && value && (Array.isArray(value) || Object.getPrototypeOf(value) === Object.prototype || Object.getPrototypeOf(value) === null);
        const found = flat ? Object.keys(value).filter(k => fixed(value[k])) : [];
        const rest = found.length ? Array.isArray(value) ? value.slice() : {...value} : value;
        for (const k of found) rest[k] = null;
        copy = clone(rest);
        for (const k of found) copy[k] = value[k];
    }
    for (const b of buffers) b.transfer();
    return {copy, ports};
}
define("structuredClone", function structuredClone(value, options) {
    if (!arguments.length) throw new TypeError("Nothing to clone");
    return carried(value, options?.transfer).copy;
});

// ---- observers ----
// js.c counts what may move an element: changes by scripts, pictures that have come, scrolling.  When the count is another one at the
// end of a turn, everything observed is looked at, at most every 16 ms.  js.c wakes the scripts for what the user does while `watching`.
const observers = new Set();
let watching = false, scrolls = false, counted = -1, fresh = false, notBefore = 0, top = scrollY, left = scrollX;
function watch(scroll) {
    if (scroll && !scrolls) { scrolls = true; top = scrollY; left = scrollX; }
    const on = scrolls || observers.size > 0;
    if (on !== watching) host(WATCH, (watching = on) ? 1 : 0);
}
// When to look again.
function look() {
    if (!watching) return Infinity;
    const count = host(EDITS), t = now();
    if (count === counted && !fresh) return Infinity;
    if (t < notBefore) return notBefore;
    counted = count;
    fresh = false;
    notBefore = t + 16;
    if (scrolls && (scrollY !== top || scrollX !== left)) { top = scrollY; left = scrollX; document.dispatchEvent(new Event("scroll", {bubbles: true})); }
    for (const o of [...observers]) o[check]();
    return fresh || host(EDITS) !== counted ? notBefore : Infinity;
}
const check = Symbol("check");
class Observer {
    #seen = new Map();                             // the element and what was told of it
    #fn;
    constructor(fn) { if (typeof fn !== "function") throw new TypeError("not a function"); this.#fn = fn; }
    #add(e, state) { this.#seen.set(e, state); observers.add(this); fresh = true; watch(); }
    #drop() { if (!this.#seen.size) { observers.delete(this); watch(); } }
    unobserve(e) { if (!(e instanceof Element)) throw new TypeError("not an Element"); if (this.#seen.delete(e)) this.#drop(); }
    disconnect() { this.#seen.clear(); this.#drop(); }
    static add(o, e, state) { if (!(e instanceof Element)) throw new TypeError("not an Element"); o.#add(e, state); }
    static has(o, e) { return o.#seen.get(e); }
    // ask(element, state): an entry when there is something new.
    static tell(o, ask) {
        const list = [];
        for (const [e, state] of o.#seen) { const entry = ask(e, state); if (entry) list.push(entry); }
        if (list.length) guarded(o.#fn, o, [list, o]);
    }
}
const {add, has, tell} = Observer;
for (const k of ["add", "has", "tell"]) delete Observer[k];
const measured = e => (host(BOX, e[id]) || "0 0 0 0 0 0 0 0").split(" ").map(Number);
class ResizeObserverEntry {
    constructor(t, target, [, , w, h, x, y, cw, ch]) {
        illegal(t);
        const box = (inlineSize, blockSize) => Object.freeze([{inlineSize, blockSize}]);
        Object.assign(this, {target, contentRect: new DOMRectReadOnly(x, y, cw, ch), borderBoxSize: box(w, h), contentBoxSize: box(cw, ch), devicePixelContentBoxSize: box(Math.round(cw), Math.round(ch))});
    }
}
class ResizeObserver extends Observer {
    observe(e, {box = "content-box"} = {}) {
        if (!["content-box", "border-box", "device-pixel-content-box"].includes(box)) throw new TypeError(`Not a box: ${String(box).slice(0, 40)}`);
        if (has(this, e)?.box !== box) add(this, e, {box, w: -1, h: -1});
    }
    [check]() {
        tell(this, (e, s) => {
            const v = measured(e), [w, h] = s.box === "border-box" ? v.slice(2, 4) : v.slice(6, 8);
            if (w === s.w && h === s.h) return null;
            s.w = w;
            s.h = h;
            return new ResizeObserverEntry(token, e, v);
        });
    }
}
class IntersectionObserverEntry {
    constructor(t, all) { illegal(t); Object.assign(this, all); }
}
class IntersectionObserver extends Observer {
    #margin;
    constructor(fn, {root = null, rootMargin = "0px", threshold = 0} = {}) {
        super(fn);
        if (root !== null && !(root instanceof Element) && root !== document) throw new TypeError("The root is an element or the document");
        const m = String(rootMargin).trim().split(/\s+/).filter(Boolean).map(v => /^([-+]?(?:\d+\.?\d*|\.\d+))(px|%)$/i.exec(v) ?? (/^[-+]?0+$/.test(v) ? [0, 0, "px"] : null));
        if (m.length > 4 || m.includes(null)) refuse("rootMargin has pixels or percent", "SyntaxError");
        const [a = [0, 0, "px"], b = a, c = a, d = b] = m.map(v => [0, +v[1], v[2].toLowerCase()]);
        this.#margin = [a, b, c, d];
        const list = (typeof threshold === "object" && threshold ? [...threshold] : [threshold]).map(Number);
        if (list.some(v => !isFinite(v))) throw new TypeError("A threshold is a number");
        if (list.some(v => v < 0 || v > 1)) throw new RangeError("Thresholds go from 0 to 1");
        if (!list.length) list.push(0);
        for (const [k, value] of Object.entries({root, rootMargin: this.#margin.map(v => v[1] + v[2]).join(" "), thresholds: Object.freeze(list.sort((x, y) => x - y))}))
            Object.defineProperty(this, k, {value, enumerable: true});
    }
    observe(e) { if (!has(this, e)) add(this, e, {index: -1, inside: false}); }
    takeRecords() { return []; }                   // they are told as soon as they are found
    [check]() {
        const {root, thresholds} = this, inner = root instanceof Element;
        let b = {left: 0, top: 0, right: width(), bottom: height()};
        if (inner) {
            // Without its border
            const r = root.getBoundingClientRect(), x = root.clientLeft, y = root.clientTop;
            b = {left: r.left + x, top: r.top + y, right: r.right - x, bottom: r.bottom - y};
        }
        const w = b.right - b.left, h = b.bottom - b.top, [mt, mr, mb, ml] = this.#margin.map(([, v, unit], i) => unit === "%" ? v * (i & 1 ? w : h) / 100 : v);
        b = {left: b.left - ml, top: b.top - mt, right: b.right + mr, bottom: b.bottom + mb};
        const bounds = new DOMRectReadOnly(b.left, b.top, Math.max(0, b.right - b.left), Math.max(0, b.bottom - b.top));
        tell(this, (e, s) => {
            const shown = boxed(e) && (!inner || (root !== e && root.contains(e))), r = e.getBoundingClientRect();
            const x = Math.max(r.left, b.left), y = Math.max(r.top, b.top), cw = Math.min(r.right, b.right) - x, ch = Math.min(r.bottom, b.bottom) - y;
            const isIntersecting = shown && cw >= 0 && ch >= 0, area = r.width * r.height;
            const intersectionRatio = !isIntersecting ? 0 : area ? Math.min(1, cw * ch / area) : 1;
            const over = thresholds.findIndex(v => v > intersectionRatio), index = !isIntersecting ? 0 : over < 0 ? thresholds.length : over;
            if (index === s.index && isIntersecting === s.inside) return null;
            s.index = index;
            s.inside = isIntersecting;
            return new IntersectionObserverEntry(token, {target: e, isIntersecting, intersectionRatio, boundingClientRect: r, rootBounds: bounds, time: performance.now(),
                                                         intersectionRect: isIntersecting ? new DOMRectReadOnly(x, y, cw, ch) : new DOMRectReadOnly()});
        });
    }
}
for (const C of [ResizeObserver, ResizeObserverEntry, IntersectionObserver, IntersectionObserverEntry]) define(C.name, C);

return {
    // Is this the stream of a body that someone reads?
    locked: body => streaming && !!body()?.locked,
    rect: (x, y, w, h) => new DOMRect(x, y, w, h),
    look, watch, carried, resized,
    flush: () => css().flush(),
    // A script of the page has ended.
    written() { ending?.(); },
};
})
