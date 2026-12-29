// Ranges and the selection, tree walkers, DOMParser, XMLSerializer and document.write().  apis.js compiles this at the first use of one of them.
(env => {
"use strict";
const {host, id, refuse, make, parsed, keep, moved, bounds, token, illegal, other, atEnd, scripts, select, wrap, ownerOf, isText, isData, rootOf, indexOf, lengthOf, childIn, following, next, rects,
   HTML_NS, DOMRect, Node} = env;
const RECT = 18, TEXT_AT = 162, DOCTYPE = 163, PARSE_PAGE = 164;                    // page.js, blood/apis.blood

// ---- documents ----
function pageOf(text) {
    text = String(text);
    const d = other(make(11, "")[id]), html = d.createElement("html");
    const start = /^(?:\s|<!--(?:(?!-->)[^])*-->)*<!doctype\s+([^\s>]+)[^>]*>/i.exec(text), attributes = /<html(\s[^>]*)>/i.exec(text);
    if (start) d.appendChild(wrap(host(DOCTYPE, 0, 0, 0, start[1].toLowerCase())));
    d.appendChild(html);
    if (attributes) {
        const e = parsed(html, `<body><p ${attributes[1]}>`).querySelector("p");
        for (const {name, value} of e?.attributes ?? []) html.setAttribute(name, value);
    }
    const n = host(PARSE_PAGE, html[id], 0, 0, text);
    if (n < 0) refuse("The page has too many nodes", "QuotaExceededError");
    const f = wrap(n);
    for (const s of select(f, "script", false)) scripts.never(s);
    html.appendChild(f);
    for (const name of ["head", "body"]) if (!html.querySelector(name)) name === "head" ? html.prepend(d.createElement(name)) : html.append(d.createElement(name));
    return d;
}

// document.write() of a script that the page has been waiting for.  The page is parsed already, so the text becomes nodes behind the script:
// at once if every element in it is closed, else with the next piece, at the latest at the end of the script.
const VOID = new Set("area base br col embed hr img input link meta source track wbr".split(" "));
const EASY = new Set("p li dt dd option optgroup tr td th tbody thead tfoot colgroup html head body".split(" "));       // may stay open
const META = /^(script|style|link|meta|title|base|noscript|template|#comment)$/;
let writing = null, written = 0;
function open(text) {
    const tags = /<!--[^]*?(-->|$)|<(\/?)([a-z][^\s\/>]*)(?:"[^"]*"|'[^']*'|[^'">])*(>|$)|<[\/!a-z]?$/gi, stack = [];
    for (let m; (m = tags.exec(text));) {
        if (m[1] !== undefined) { if (!m[1]) return true; continue; }
        if (!m[4]) return true;
        const name = m[3].toLowerCase();
        if (m[2]) { const i = stack.lastIndexOf(name); if (i >= 0) stack.length = i; }
        else if (/^(script|style|textarea|title)$/.test(name)) {
            const end = text.toLowerCase().indexOf("</" + name, tags.lastIndex);
            if (end < 0) return true;
            tags.lastIndex = end;
            stack.push(name);
        } else if (!VOID.has(name) && !EASY.has(name) && !/\/>$/.test(m[0])) stack.push(name);
    }
    return stack.length > 0;
}
function write(text) {
    const script = scripts.reading();
    if (!script || !script.isConnected) { console.warn("document.write() after the page is read is ignored"); return; }
    if ((written += text.length) > 1 << 20) { console.warn("document.write(): too much"); return; }
    if (writing?.script !== script) writing = {script, last: script, below: null, text: ""};
    writing.text += text;
    if (!open(writing.text)) flush();
}
function flush() {
    const w = writing, text = w.text;
    w.text = "";
    if (!text) return;
    const parent = w.last.parentNode;
    if (!parent) return;
    const f = parsed(parent.nodeType === 1 ? parent : document.body, text), found = select(f, "script", false);
    const put = (into, n, after) => into.insertBefore(n, after ? after.nextSibling : into.firstChild);
    for (const n of f.childNodes) {
        // What a head cannot have begins the body.
        if (w.below || (parent.localName === "head" && !META.test(n.localName ?? n.nodeName) && (n.nodeType !== 3 || n.data.trim()))) {
            const body = document.body;
            put(body, n, w.below?.parentNode === body ? w.below : null);
            w.below = n;
        } else {
            put(parent, n, w.last);
            w.last = n;
        }
    }
    scripts.soon(found.filter(s => s.isConnected));
}

atEnd(() => { if (writing) { flush(); writing = null; } });

class DOMParser {
    parseFromString(text, type) {
        type = String(type);
        if (type === "text/html") return pageOf(text);
        if (!["text/xml", "application/xml", "application/xhtml+xml", "image/svg+xml"].includes(type)) throw new TypeError(`Not a type of document: ${type}`);
        // Scripts look for this element.
        const d = other(make(11, "")[id], type), e = d.createElement("parsererror");
        e.textContent = "There is no parser for XML here";
        d.appendChild(e);
        return d;
    }
}
const escaped = (s, more) => s.replace(more ? /[&<>"\t\n\r]/g : /[&<>]/g, c => ({"&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;"}[c] ?? `&#x${c.charCodeAt(0).toString(16).toUpperCase()};`));
function xml(n, around, out) {
    if (isText(n)) out.push(escaped(n.data));
    else if (n.nodeType === 8) out.push(`<!--${n.data}-->`);
    else if (n.nodeType === 10) out.push(`<!DOCTYPE ${n.name}>`);
    else if (n.nodeType !== 1) for (const c of n.childNodes) xml(c, around, out);
    else {
        const ns = n.namespaceURI, inside = (n.content ?? n).childNodes;
        out.push(`<${n.localName}`);
        if (ns !== around && !n.hasAttribute("xmlns")) out.push(` xmlns="${ns}"`);
        for (const {name, value} of n.attributes) out.push(` ${name}="${escaped(value, true)}"`);
        if (!inside.length && (ns !== HTML_NS || VOID.has(n.localName))) { out.push(ns === HTML_NS ? " />" : "/>"); return; }
        out.push(">");
        for (const c of inside) xml(c, ns, out);
        out.push(`</${n.localName}>`);
    }
}
class XMLSerializer {
    serializeToString(n) {
        if (!(n instanceof Node)) throw new TypeError("not a Node");
        const out = [];
        xml(n, null, out);
        return out.join("");
    }
}

// ---- walkers ----
const [ACCEPT, REJECT, SKIP] = [1, 2, 3];
class Walker {
    #busy = false;
    constructor(t, root, show = 0xffffffff, filter = null) {
        illegal(t);
        if (!(root instanceof Node)) throw new TypeError("not a Node");
        for (const [k, v] of Object.entries({root, whatToShow: show === null ? 0 : show >>> 0, filter})) Object.defineProperty(this, k, {value: v, enumerable: true});
    }
    test(n) {
        if (this.#busy) refuse("The filter asks for itself", "InvalidStateError");
        if (!(this.whatToShow >>> (n.nodeType - 1) & 1)) return SKIP;
        const f = this.filter;
        if (!f) return ACCEPT;
        this.#busy = true;
        try { return +(typeof f === "function" ? f(n) : f.acceptNode(n)); } finally { this.#busy = false; }
    }
    static { Object.defineProperty(this.prototype, "test", {enumerable: false}); }
}
const test = Walker.prototype.test;
delete Walker.prototype.test;
class TreeWalker extends Walker {
    #at;
    constructor(...a) { super(...a); this.#at = this.root; }
    get currentNode() { return this.#at; }
    set currentNode(n) { if (!(n instanceof Node)) throw new TypeError("not a Node"); this.#at = n; }
    #go(n) { return this.#at = n; }
    parentNode() {
        for (let n = this.#at; n && n !== this.root;) if ((n = n.parentNode) && test.call(this, n) === ACCEPT) return this.#go(n);
        return null;
    }
    #child(first, beside) {
        for (let n = this.#at[first]; n;) {
            const r = test.call(this, n);
            if (r === ACCEPT) return this.#go(n);
            if (r === SKIP && n[first]) { n = n[first]; continue; }
            while (!n[beside]) if (!(n = n.parentNode) || n === this.root || n === this.#at) return null;
            n = n[beside];
        }
        return null;
    }
    firstChild() { return this.#child("firstChild", "nextSibling"); }
    lastChild() { return this.#child("lastChild", "previousSibling"); }
    #sibling(first, beside) {
        let n = this.#at;
        if (n === this.root) return null;
        for (;;) {
            for (let s = n[beside]; s;) {
                n = s;
                const r = test.call(this, n);
                if (r === ACCEPT) return this.#go(n);
                s = r === REJECT || !n[first] ? n[beside] : n[first];
            }
            if (!(n = n.parentNode) || n === this.root || test.call(this, n) === ACCEPT) return null;
        }
    }
    nextSibling() { return this.#sibling("firstChild", "nextSibling"); }
    previousSibling() { return this.#sibling("lastChild", "previousSibling"); }
    previousNode() {
        for (let n = this.#at; n !== this.root;) {
            for (let s; (s = n.previousSibling);) {
                n = s;
                let r;
                while ((r = test.call(this, n)) !== REJECT && n.lastChild) n = n.lastChild;
                if (r === ACCEPT) return this.#go(n);
            }
            if (n === this.root || !(n = n.parentNode)) return null;
            if (test.call(this, n) === ACCEPT) return this.#go(n);
        }
        return null;
    }
    nextNode() {
        for (let n = this.#at, r = ACCEPT;;) {
            n = (r !== REJECT && n.firstChild) || following(n, this.root);
            if (!n) return null;
            if ((r = test.call(this, n)) === ACCEPT) return this.#go(n);
        }
    }
}
class NodeIterator extends Walker {
    #at;
    #before = true;
    constructor(...a) { super(...a); this.#at = this.root; keep(this); }
    get referenceNode() { return this.#at; }
    get pointerBeforeReferenceNode() { return this.#before; }
    nextNode() {
        for (let n = this.#at, before = this.#before;;) {
            if (before) before = false; else if (!(n = next(n, this.root))) return null;
            if (test.call(this, n) === ACCEPT) { this.#before = false; return this.#at = n; }
        }
    }
    previousNode() {
        for (let n = this.#at, before = this.#before;;) {
            if (!before) before = true;
            else {
                if (n === this.root) return null;
                if (!n.previousSibling) n = n.parentNode;
                else for (n = n.previousSibling; n.lastChild;) n = n.lastChild;
            }
            if (test.call(this, n) === ACCEPT) { this.#before = true; return this.#at = n; }
        }
    }
    detach() {}
    // `gone` were in `parent` between two others.
    static removed(it, gone, parent, before, after) {
        if (!gone.some(n => n.contains(it.#at)) || gone.some(n => n.contains(it.root))) return;
        if (it.#before) {
            const n = after ?? following(parent, it.root);
            if (n && it.root.contains(n)) { it.#at = n; return; }
            it.#before = false;
        }
        let n = before;
        while (n?.lastChild) n = n.lastChild;
        it.#at = n ?? parent;
    }
}
const {removed} = NodeIterator;
delete NodeIterator.removed;
Object.defineProperty(NodeIterator.prototype, moved, {value(...a) { removed(this, ...a); }});

// ---- ranges ----

// A boundary: in a text the number of characters, else the child it is before (null: the end).
const spot = (node, offset) => {
    if (!(node instanceof Node)) throw new TypeError("not a Node");
    if (node.nodeType === 10) refuse("Not in a doctype", "InvalidNodeTypeError");
    offset >>>= 0;
    if (isData(node)) { if (offset > node.length) refuse("Beyond the end", "IndexSizeError"); return {node, at: offset, next: null}; }
    let n = node.firstChild;
    for (let i = offset; i; i--) { if (!n) refuse("Beyond the end", "IndexSizeError"); n = n.nextSibling; }
    return {node, at: 0, next: n};
};
const beside = (n, after) => { if (!(n instanceof Node)) throw new TypeError("not a Node"); const p = n.parentNode; if (!p) refuse("The node is nowhere", "InvalidNodeTypeError"); return {node: p, at: 0, next: after ? n.nextSibling : n}; };
const offset = b => isData(b.node) ? b.at : b.next ? indexOf(b.next) : lengthOf(b.node);
const order = (a, b) => {
    if (a.node === b.node) return Math.sign(offset(a) - offset(b));
    if (a.node.contains(b.node)) return !a.next || a.next !== childIn(a.node, b.node) && a.next.compareDocumentPosition(b.node) & 2 ? 1 : -1;
    if (b.node.contains(a.node)) return -order(b, a);
    return a.node.compareDocumentPosition(b.node) & 4 ? -1 : 1;
};
// What is in `node` from a to b (null: its begin, its end): copied into `into`, or taken out, or both.  a.way and b.way:
// the nodes from the outermost one to theirs; `node` is number i of them.
const way = (top, n) => { const out = []; for (; n !== top; n = n.parentNode) out.push(n); out.push(top); return out.reverse(); };
function part(node, a, b, into, take, i = 0) {
    if (isData(node)) {
        const from = a ? a.at : 0, to = b ? b.at : node.length;
        if (into) into.data = node.data.slice(from, to);
        if (take) node.replaceData(from, to - from, "");
        return;
    }
    const first = !a ? node.firstChild : a.node === node ? a.next : a.way[i + 1], split = b && b.node !== node;
    const last = !b ? null : split ? b.way[i + 1] : b.next;
    const shell = n => { if (!into) return null; const c = n.cloneNode(false); into.appendChild(c); return c; };
    for (let n = first, after; n && n !== last; n = after) {
        after = n.nextSibling;
        if (n === first && a && a.node !== node) part(n, a, null, shell(n), take, i + 1);
        else if (!take) into.appendChild(n.cloneNode(true));
        else if (into) into.appendChild(n);
        else n.remove();
    }
    if (split && last) part(last, null, b, shell(last), take, i + 1);
}
class AbstractRange {
    constructor() { if (new.target === AbstractRange) throw new TypeError("Illegal constructor"); }
    get startContainer() { return this[bounds][0].node; }
    get startOffset() { return offset(this[bounds][0]); }
    get endContainer() { return this[bounds][1].node; }
    get endOffset() { return offset(this[bounds][1]); }
    get collapsed() { const [a, b] = this[bounds]; return a.node === b.node && a.at === b.at && a.next === b.next; }
}
class StaticRange extends AbstractRange {
    constructor(o) { super(); Object.defineProperty(this, bounds, {value: [spot(o.startContainer, o.startOffset), spot(o.endContainer, o.endOffset)]}); }
}
class Range extends AbstractRange {
    constructor(d = document) {
        super();
        const start = {node: d, at: 0, next: d.firstChild};
        Object.defineProperty(this, bounds, {value: [start, {...start}]});
        keep(this);
    }
    #set(which, b) {
        const all = this[bounds], o = all[1 - which];
        all[which] = b;
        if (rootOf(b.node) !== rootOf(o.node) || (which ? order(o, b) > 0 : order(b, o) > 0)) all[1 - which] = {...b};
    }
    setStart(n, i) { this.#set(0, spot(n, i)); }
    setEnd(n, i) { this.#set(1, spot(n, i)); }
    setStartBefore(n) { this.#set(0, beside(n, false)); }
    setStartAfter(n) { this.#set(0, beside(n, true)); }
    setEndBefore(n) { this.#set(1, beside(n, false)); }
    setEndAfter(n) { this.#set(1, beside(n, true)); }
    collapse(start = false) { const all = this[bounds]; all[start ? 1 : 0] = {...all[start ? 0 : 1]}; }
    selectNode(n) { const all = this[bounds]; [all[0], all[1]] = [beside(n, false), beside(n, true)]; }
    selectNodeContents(n) { const all = this[bounds]; [all[0], all[1]] = [spot(n, 0), isData(n) ? spot(n, n.length) : {node: n, at: 0, next: null}]; }
    get commonAncestorContainer() { const [a, b] = this[bounds]; let n = a.node; while (!n.contains(b.node)) n = n.parentNode; return n; }
    cloneRange() { const r = new Range(), [a, b] = this[bounds]; r[bounds][0] = {...a}; r[bounds][1] = {...b}; return r; }
    detach() {}
    compareBoundaryPoints(how, o) {
        if (!(o instanceof Range)) throw new TypeError("not a Range");
        if (!(how >= 0 && how <= 3)) refuse("Not a way to compare", "NotSupportedError");
        if (rootOf(this.startContainer) !== rootOf(o.startContainer)) refuse("In another tree", "WrongDocumentError");
        return order(this[bounds][how === 1 || how === 2 ? 1 : 0], o[bounds][how === 2 || how === 3 ? 1 : 0]);
    }
    comparePoint(n, i) {
        const p = spot(n, i), [a, b] = this[bounds];
        if (rootOf(n) !== rootOf(a.node)) refuse("In another tree", "WrongDocumentError");
        return order(p, a) < 0 ? -1 : order(p, b) > 0 ? 1 : 0;
    }
    isPointInRange(n, i) { return rootOf(n) === rootOf(this.startContainer) && this.comparePoint(n, i) === 0; }
    intersectsNode(n) {
        if (rootOf(n) !== rootOf(this.startContainer)) return false;
        if (!n.parentNode) return true;
        const [a, b] = this[bounds];
        return order(beside(n, false), b) < 0 && order(beside(n, true), a) > 0;
    }
    #contents(copy, take) {
        const [a, b] = this[bounds].map(b => ({...b})), out = copy ? (ownerOf(a.node) ?? a.node).createDocumentFragment() : null;
        if (this.collapsed) return out;
        const top = this.commonAncestorContainer, inside = a.node.contains(b.node);
        // Afterwards the range is where it began, or behind the outermost element that keeps a part of it.
        const rest = b.node === a.node ? b.next : childIn(a.node, b.node);
        let left = a.node;
        if (!inside) while (!left.parentNode.contains(b.node)) left = left.parentNode;
        let into = out;
        if (out && isData(top)) out.appendChild(into = top.cloneNode(false));
        a.way = way(top, a.node);
        b.way = way(top, b.node);
        part(top, a, b, into, take);
        if (take) {
            const end = !inside ? beside(left, true) : isData(a.node) ? {node: a.node, at: a.at, next: null} : {node: a.node, at: 0, next: rest};
            this[bounds][0] = {...end};
            this[bounds][1] = {...end};
        }
        return out;
    }
    cloneContents() { return this.#contents(true, false); }
    extractContents() { return this.#contents(true, true); }
    deleteContents() { this.#contents(false, true); }
    insertNode(n) {
        if (!(n instanceof Node)) throw new TypeError("not a Node");
        const a = this[bounds][0], c = a.node;
        if ((isData(c) && (!isText(c) || !c.parentNode)) || n === c) refuse("Nothing can go there", "HierarchyRequestError");
        const into = isText(c) ? c.parentNode : c;
        if (n.contains(into) || n.nodeType === 9) refuse("The node cannot go there", "HierarchyRequestError");
        let before = isText(c) ? c.splitText(a.at) : a.next;
        if (before === n) before = n.nextSibling;
        n.remove?.();
        const last = n.nodeType === 11 ? n.lastChild : n;
        into.insertBefore(n, before);
        if (this.collapsed && last) this[bounds][1] = beside(last, true);
    }
    surroundContents(n) {
        const [a, b] = this[bounds], top = this.commonAncestorContainer;
        for (const x of [a.node, b.node]) if (x !== top && (!isText(x) || x.parentNode !== top)) refuse("The range has a part of an element", "InvalidStateError");
        if ([9, 10, 11].includes(n.nodeType)) refuse("Not around anything", "InvalidNodeTypeError");
        const inside = this.extractContents();
        if (n.firstChild) n.replaceChildren();
        this.insertNode(n);
        n.appendChild(inside);
        this.selectNode(n);
    }
    createContextualFragment(markup) {
        let e = this.startContainer;
        if (e.nodeType !== 1) e = e.parentElement;
        return parsed(!e || e.localName === "html" ? make(1, "body") : e, markup, true);
    }
    toString() {
        const [a, b] = this[bounds];
        if (a.node === b.node && isText(a.node)) return a.node.data.slice(a.at, b.at);
        const out = [], end = stop(b);
        for (let n = begin(a); n && n !== end; n = next(n)) if (isText(n)) out.push(n === a.node ? n.data.slice(a.at) : n.data);
        if (isText(b.node)) out.push(b.node.data.slice(0, b.at));
        return out.join("");
    }
    getClientRects() {
        const [a, b] = this[bounds], out = [], top = scrollY, left = scrollX;
        if (!a.node.isConnected) return rects(out);
        const text = (n, from, to) => {
            const v = (host(TEXT_AT, n[id], from, to) || "").split(" ").map(Number);
            for (let i = 0; i + 4 < v.length; i += 4) out.push(new DOMRect(v[i] - left, v[i + 1] - top, v[i + 2], v[i + 3]));
        };
        if (a.node === b.node && isText(a.node)) { text(a.node, a.at, b.at); return rects(out); }
        const end = stop(b);
        let count = 0, chosen = null;
        for (let n = begin(a); n && n !== end && count++ < 10000; n = next(n)) {
            if (isText(n)) text(n, n === a.node ? a.at : 0, n.length);
            else if (n.nodeType === 1 && !chosen?.contains(n) && !n.contains(b.node)) {
                chosen = n;
                if (host(RECT, n[id])) out.push(n.getBoundingClientRect());
            }
        }
        if (isText(b.node)) text(b.node, 0, b.at);
        return rects(out);
    }
    getBoundingClientRect() {
        const all = this.getClientRects(), full = all.filter(r => r.width || r.height), use = full.length ? full : all;
        if (!use.length) return new DOMRect();
        const x = Math.min(...use.slice(0, 10000).map(r => r.left)), y = Math.min(...use.slice(0, 10000).map(r => r.top));
        return new DOMRect(x, y, Math.max(...use.slice(0, 10000).map(r => r.right)) - x, Math.max(...use.slice(0, 10000).map(r => r.bottom)) - y);
    }
}
// The first node that begins in the range, and the first behind it.
const begin = a => isData(a.node) ? a.node : a.next ?? following(a.node);
const stop = b => isData(b.node) ? b.node : b.next ?? following(b.node);
["START_TO_START", "START_TO_END", "END_TO_END", "END_TO_START"].forEach((k, i) => { Range[k] = Range.prototype[k] = i; });

// Nothing is shown as selected, and a person cannot select: it is what scripts put into it.
class Selection {
    #range = null;
    #back = false;
    constructor(t) { illegal(t); }
    #end(i) { const r = this.#range; return r && r[bounds][this.#back ? 1 - i : i]; }
    get rangeCount() { return this.#range ? 1 : 0; }
    get type() { return !this.#range ? "None" : this.#range.collapsed ? "Caret" : "Range"; }
    get isCollapsed() { return this.#range?.collapsed ?? true; }
    get direction() { return !this.#range || this.isCollapsed ? "none" : this.#back ? "backward" : "forward"; }
    get anchorNode() { return this.#end(0)?.node ?? null; }
    get anchorOffset() { const b = this.#end(0); return b ? offset(b) : 0; }
    get focusNode() { return this.#end(1)?.node ?? null; }
    get focusOffset() { const b = this.#end(1); return b ? offset(b) : 0; }
    getRangeAt(i) { if (i !== 0 || !this.#range) refuse("There is no such range", "IndexSizeError"); return this.#range; }
    addRange(r) {
        if (!(r instanceof Range)) throw new TypeError("not a Range");
        if (!this.#range && rootOf(r.startContainer) === document) { this.#range = r; this.#back = false; }
    }
    removeRange(r) { if (r !== this.#range) refuse("Not in the selection", "NotFoundError"); this.#range = null; }
    removeAllRanges() { this.#range = null; }
    empty() { this.#range = null; }
    setBaseAndExtent(a, i, b, j) {
        const from = spot(a, i), to = spot(b, j), r = new Range();
        if (rootOf(a) !== document || rootOf(b) !== document) return;
        this.#back = order(from, to) > 0;
        [r[bounds][0], r[bounds][1]] = this.#back ? [to, from] : [from, to];
        this.#range = r;
    }
    collapse(n, i = 0) { if (n === null) this.#range = null; else this.setBaseAndExtent(n, i, n, i); }
    setPosition(n, i) { this.collapse(n, i); }
    extend(n, i = 0) {
        if (!this.#range) refuse("There is no range", "InvalidStateError");
        this.setBaseAndExtent(this.anchorNode, this.anchorOffset, n, i);
    }
    collapseToStart() { this.#to(true); }
    collapseToEnd() { this.#to(false); }
    #to(start) { if (!this.#range) refuse("There is no range", "InvalidStateError"); const r = this.#range.cloneRange(); r.collapse(start); this.#range = r; this.#back = false; }
    selectAllChildren(n) { const r = new Range(); r.selectNodeContents(n); if (rootOf(n) === document) { this.#range = r; this.#back = false; } }
    deleteFromDocument() { this.#range?.deleteContents(); }
    containsNode(n, partly = false) {
        const r = this.#range;
        if (!r || rootOf(n) !== document) return false;
        if (partly) return r.intersectsNode(n);
        return order(r[bounds][0], spot(n, 0)) <= 0 && order(r[bounds][1], isData(n) ? spot(n, n.length) : {node: n, at: 0, next: null}) >= 0;
    }
    toString() { return this.#range ? String(this.#range) : ""; }
}
return {write, DOMParser, XMLSerializer, TreeWalker, NodeIterator, AbstractRange, StaticRange, Range, Selection};
})
