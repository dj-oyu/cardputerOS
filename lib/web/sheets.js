// Style sheets as scripts see them: document.styleSheets, <style>.sheet and its rules, sheets that scripts make.
// apis.js compiles this at the first use.  Rules are read here, by themselves; the renderer gets the text of a whole sheet
// that was changed (blood/apis.blood), once at the end of the turn or before something asks how the page looks.
(env => {
"use strict";
const {host, id, refuse, select, styleOf, at, changed, plain, classes: {HTMLElement}} = env;
const SHEET = 171, TEXT = 172;                   // web.h
const own = Symbol("own"), token = Symbol();
const illegal = t => { if (t !== token) throw new TypeError("Illegal constructor"); };
const listed = (C, names) => { for (const k of names.split(" ")) Object.defineProperty(C.prototype, k, {...Object.getOwnPropertyDescriptor(C.prototype, k), enumerable: true}); };

// ---- the text ----
const PIECE = /[^"'\\/{}()[\];]+|\\[^]|\/\*[^]*?(?:\*\/|$)|"(?:[^"\\\n]|\\[^])*"?|'(?:[^'\\\n]|\\[^])*'?|[^]/y;
const COMMENT = /("(?:[^"\\\n]|\\[^])*"?|'(?:[^'\\\n]|\\[^])*'?)|\/\*[^]*?(?:\*\/|$)/g;
const bare = s => (s.includes("/*") ? s.replace(COMMENT, (_, string) => string ?? " ") : s).trim();
/** Calls found(head, body) for every rule of the text; body is null for `@import "x";`.  With `inside`, declarations are
    between the rules: loose(text) gets those. */
function split(text, found, inside, loose) {
    let from = 0, depth = 0, open = -1, blocks = 0, before = "";
    PIECE.lastIndex = 0;
    for (let m; PIECE.lastIndex < text.length && (m = PIECE.exec(text));) {
        const c = m[0], i = m.index;
        if (c === "(" && /url$/i.test(before) && !/^\s*["']/.test(text.slice(i + 1, i + 40))) {
            const end = text.indexOf(")", i);            // an address without quotes: nothing in it counts
            PIECE.lastIndex = end < 0 ? text.length : end + 1;
        } else if (c === "{") {
            if (!blocks++) open = i;
        } else if (blocks) {
            if (c === "}" && !--blocks) {
                const head = bare(text.slice(from, open)).replace(/^(?:<!--|-->|\s)+/, "");
                // `--x: {...}` is a declaration
                if (inside && /^--[\w-]+\s*:/.test(head)) { before = c; continue; }
                found(head, text.slice(open + 1, i));
                from = i + 1;
            }
        } else if (c === "(" || c === "[") depth++;
        else if (c === ")" || c === "]") { if (depth) depth--; }
        else if (c === ";" && !depth) {
            const head = bare(text.slice(from, i)).replace(/^(?:<!--|-->|\s)+/, "");
            if (head[0] === "@") found(head, null);
            else if (inside) loose(head);
            else { before = c; continue; }
            from = i + 1;
        }
        before = c;
    }
    const rest = bare(blocks ? text.slice(from, open) : text.slice(from));
    if (blocks) found(rest, text.slice(open + 1));                  // the end of the text closes everything
    else if (rest[0] === "@") found(rest, null);
    else if (inside && rest) loose(rest);
}
const KINDS = new Map();                         // name of an at-rule -> its class
/** One rule, or null for what is none. */
function made(head, body, sheet, parent) {
    if (!head) return null;
    if (head[0] !== "@") return body === null ? null : new (parent instanceof CSSKeyframesRule ? CSSKeyframeRule : CSSStyleRule)(token, head, body, sheet, parent);
    const name = /^@([\w-]*)/.exec(head)[1].toLowerCase();
    if (!name || name === "charset") return null;
    const C = name === "layer" ? body === null ? CSSLayerStatementRule : CSSLayerBlockRule : KINDS.get(name.replace(/^-\w+-(?=keyframes)/, "")) ?? CSSRule;
    if ((body === null) !== /^(?:import|namespace)$/.test(name) && name !== "layer" && KINDS.has(name)) return null;
    return new C(token, head, body, sheet, parent);
}
function listOf(text, sheet, parent) {
    const out = ruleList();
    split(text, (head, body) => { const r = made(head, body, sheet, parent); if (r) out.push(r); }, false);
    return out;
}
const ruleList = () => { const out = []; Object.defineProperty(out, "item", {value: i => out[i] ?? null}); return out; };
const whole = r => r[own].changed ? r[own].write() : r[own].body === null ? r[own].head + ";" : `${r[own].head}{${r[own].body}}`;
function touch(r) {
    const {sheet} = r[own];
    for (; r; r = r[own].parent) r[own].changed = true;
    if (!sheet) return;
    sheet[own].changed = true;
    edited(sheet);
}
function insert(list, text, i, sheet, parent) {
    text = String(text);
    i = Math.trunc(+i) || 0;
    const all = listOf(text, sheet, parent);
    if (all.length !== 1) refuse("It is not one rule", "SyntaxError");
    if (i < 0 || i > list.length) refuse(`There is no place ${i}`, "IndexSizeError");
    list.splice(i, 0, all[0]);
    return i;
}
function drop(list, i) {
    i = Math.trunc(+i) || 0;
    if (i < 0 || i >= list.length) refuse(`There is no rule ${i}`, "IndexSizeError");
    const [r] = list.splice(i, 1);
    r[own].sheet = r[own].parent = null;
}

// ---- rules ----
class CSSRule {
    constructor(t, head, body, sheet, parent) {
        illegal(t);
        // changed: write() makes the text, the one it came from is no longer right
        Object.defineProperty(this, own, {value: {head, body, sheet, parent, changed: false, write: () => `${this[own].head}{${this[own].body}}`}});
    }
    get cssText() { return whole(this).trim(); }
    set cssText(_) {}
    get parentStyleSheet() { return this[own].sheet; }
    get parentRule() { return this[own].parent; }
    get type() { return this.constructor.number ?? 0; }
}
["STYLE", "CHARSET", "IMPORT", "MEDIA", "FONT_FACE", "PAGE", "KEYFRAMES", "KEYFRAME", "MARGIN", "NAMESPACE", "COUNTER_STYLE", "SUPPORTS"].forEach((k, i) => {
    CSSRule[k + "_RULE"] = CSSRule.prototype[k + "_RULE"] = i + 1;
});
listed(CSSRule, "cssText parentStyleSheet parentRule type");
const condition = r => r[own].head.replace(/^@[\w-]+\s*/, "");
// A rule with rules in it.
class CSSGroupingRule extends CSSRule {
    constructor(...a) {
        super(...a);
        this[own].write = () => `${this[own].head}{${this.cssRules.map(whole).join("\n")}}`;
    }
    get cssRules() { return this[own].rules ??= listOf(this[own].body, this[own].sheet, this); }
    insertRule(text, i = 0) { i = insert(this.cssRules, text, i, this[own].sheet, this); touch(this); return i; }
    deleteRule(i) { drop(this.cssRules, i); touch(this); }
    get cssText() { return `${this[own].head} {\n${this.cssRules.map(r => `  ${r.cssText}\n`).join("")}}`; }
    set cssText(_) {}
}
listed(CSSGroupingRule, "cssRules insertRule deleteRule");
class CSSConditionRule extends CSSGroupingRule { get conditionText() { return condition(this); } }
class CSSMediaRule extends CSSConditionRule {
    static number = 4;
    get media() { return this[own].media ??= new MediaList(token, () => condition(this), v => { this[own].head = `@media ${v}`; void this.cssRules; touch(this); }); }
    set media(v) { this.media.mediaText = v; }
}
class CSSSupportsRule extends CSSConditionRule { static number = 12; }
class CSSContainerRule extends CSSConditionRule {
    get containerName() { return /^(?!not\b)[\w-]*/i.exec(condition(this))[0]; }
    get containerQuery() { return condition(this).slice(this.containerName.length).trim(); }
}
class CSSLayerBlockRule extends CSSGroupingRule { get name() { return condition(this); } }
class CSSLayerStatementRule extends CSSRule { get nameList() { return condition(this).split(",").map(s => s.trim()); } }
class CSSImportRule extends CSSRule {
    static number = 3;
    get href() { const m = /^@import\s*(?:url\(\s*)?(?:"([^"]*)"|'([^']*)'|([^\s)]*))/i.exec(this[own].head); return m?.[1] ?? m?.[2] ?? m?.[3] ?? ""; }
    get media() { return new MediaList(token, () => condition(this).replace(/^(?:url\([^)]*\)|"[^"]*"|'[^']*')\s*/i, ""), () => {}); }
    get styleSheet() { return null; }
}
class CSSNamespaceRule extends CSSRule { static number = 10; }
/** What a rule and its declarations have in common: `style`, which works like that of an element. */
function declared(r) {
    const s = r[own];
    if (s.style) return s.style;
    const text = () => {
        if (s.text === undefined) {
            if (!s.body.includes("{")) { s.text = bare(s.body); s.rules ??= ruleList(); }
            else {
                const all = [], rules = ruleList();
                split(s.body, (head, body) => { const n = made(head, body, s.sheet, r); if (n) rules.push(n); }, true, d => { if (d) all.push(d); });
                s.text = all.join("; ");
                s.rules ??= rules;
            }
        }
        return s.text;
    };
    s.write = () => `${s.head}{${text()}${s.rules.length ? `${/;\s*$/.test(s.text) || !s.text ? "" : ";"}${s.rules.map(whole).join("\n")}` : ""}}`;
    return s.style = styleOf({getAttribute: text, setAttribute(_, v) { text(); s.text = String(v); touch(r); }}, r);
}
const spelled = r => { const all = declared(r); let out = ""; for (let i = 0; i < all.length; i++) { const k = all[i], p = all.getPropertyPriority(k); out += `${k}: ${all.getPropertyValue(k)}${p && " !" + p}; `; } return out; };
const giveStyle = C => Object.defineProperty(C.prototype, "style", {configurable: true, enumerable: true, get() { return declared(this); }, set(v) { declared(this).cssText = v; }});
class CSSStyleRule extends CSSGroupingRule {
    static number = 1;
    get selectorText() { return this[own].head.replace(/\s+/g, " "); }
    set selectorText(v) { v = bare(String(v)); if (!v || /[{};]/.test(v)) return; declared(this).length; this[own].head = v; touch(this); }
    get cssRules() { declared(this).length; return this[own].rules; }
    get cssText() { const inner = this.cssRules.map(r => `  ${r.cssText}\n`).join(""); return `${this.selectorText} { ${inner ? `\n  ${spelled(this)}\n${inner}` : spelled(this)}}`; }
    set cssText(_) {}
}
giveStyle(CSSStyleRule);
class CSSKeyframeRule extends CSSRule {
    static number = 8;
    get keyText() { return this[own].head; }
    set keyText(v) { declared(this).length; this[own].head = String(v); touch(this); }
    get cssText() { return `${this.keyText} { ${spelled(this)}}`; }
    set cssText(_) {}
}
giveStyle(CSSKeyframeRule);
class CSSKeyframesRule extends CSSGroupingRule {
    static number = 7;
    get name() { return condition(this).replace(/^(["'])(.*)\1$/, "$2"); }
    set name(v) { void this.cssRules; this[own].head = `@keyframes ${v}`; touch(this); }
    get length() { return this.cssRules.length; }
    appendRule(text) { this.insertRule(text, this.cssRules.length); }
    findRule(key) { return this.cssRules.findLast(r => r.keyText.replace(/\s/g, "") === String(key).replace(/\s/g, "")) ?? null; }
    deleteRule(key) { const i = this.cssRules.indexOf(this.findRule(key)); if (i >= 0) super.deleteRule(i); }
}
class CSSFontFaceRule extends CSSRule {
    static number = 5;
    get cssText() { return `@font-face { ${spelled(this)}}`; }
    set cssText(_) {}
}
giveStyle(CSSFontFaceRule);
class CSSPageRule extends CSSRule { static number = 6; get selectorText() { return condition(this); } }
giveStyle(CSSPageRule);
class CSSPropertyRule extends CSSRule { get name() { return condition(this); } }
for (const [k, C] of Object.entries({media: CSSMediaRule, supports: CSSSupportsRule, container: CSSContainerRule, import: CSSImportRule, namespace: CSSNamespaceRule,
                                     keyframes: CSSKeyframesRule, "font-face": CSSFontFaceRule, page: CSSPageRule, property: CSSPropertyRule})) KINDS.set(k, C);

class MediaList {
    #read; #write;
    constructor(t, read, write) { illegal(t); this.#read = read; this.#write = write; }
    #all() { return this.#read().split(",").map(s => s.trim()).filter(Boolean); }
    get mediaText() { return this.#all().join(", "); }
    set mediaText(v) { this.#write(String(v ?? "").trim()); }
    get length() { return this.#all().length; }
    item(i) { return this.#all()[i] ?? null; }
    appendMedium(m) { const all = this.#all(); if (!all.includes(m)) this.#write([...all, m].join(", ")); }
    deleteMedium(m) { const all = this.#all(); if (!all.includes(m)) refuse(`It has no ${m}`, "NotFoundError"); this.#write(all.filter(x => x !== m).join(", ")); }
    toString() { return this.mediaText; }
}

// ---- sheets ----
const dirty = new Set();                         // sheets of elements; `document` for those it has adopted
function edited(sheet) {
    const s = sheet[own];
    if (s.node) dirty.add(sheet);
    else if (adopted.includes(sheet)) dirty.add(document);
    else return;
    const was = at();
    changed();
    if (s.seen === was) s.seen = at();           // its element still says the same
}
class StyleSheet {
    get type() { return "text/css"; }
    get href() { return this[own].href; }
    get ownerNode() { return this[own].node; }
    get parentStyleSheet() { return null; }
    get title() { return this[own].node?.getAttribute("title") || null; }
    get media() {
        const s = this[own];
        return s.media ??= s.node ? new MediaList(token, () => s.node.getAttribute("media") ?? "", v => s.node.setAttribute("media", v))
                                  : new MediaList(token, () => s.medium, v => { s.medium = v; edited(this); });
    }
    set media(v) { this.media.mediaText = v; }
    get disabled() { return this[own].disabled; }
    set disabled(v) { if (this[own].disabled !== (v = !!v)) { this[own].disabled = v; edited(this); } }
}
listed(StyleSheet, "type href ownerNode parentStyleSheet title media disabled");
/** The rules of a sheet that scripts may read. */
function open(sheet) {
    const s = sheet[own];
    if (s.closed) refuse("The sheet is one of another site", "SecurityError");
    return s.rules ??= listOf(s.text, sheet, null);
}
class CSSStyleSheet extends StyleSheet {
    constructor(options, node, href, text) {
        super();
        const inner = options === token, medium = inner ? "" : options?.media;
        Object.defineProperty(this, own, {value: {node: inner ? node : null, href: inner ? href : null, text: inner ? text : "", closed: text === null, rules: null,
            disabled: !inner && !!options?.disabled, medium: medium === undefined ? "" : String(medium?.mediaText ?? medium), changed: false, seen: 0}});
    }
    get ownerRule() { return null; }
    get cssRules() { return open(this); }
    get rules() { return open(this); }
    insertRule(text, i = 0) {
        const list = open(this);
        if (!this[own].node && /^\s*@import/i.test(text)) refuse("A sheet of a script imports nothing", "SyntaxError");
        i = insert(list, text, i, this, null);
        this[own].changed = true;
        edited(this);
        return i;
    }
    deleteRule(i) { drop(open(this), i); this[own].changed = true; edited(this); }
    addRule(selector = "undefined", block = "undefined", i = this.cssRules.length) { this.insertRule(`${selector}{${block}}`, i); return -1; }
    removeRule(i = 0) { this.deleteRule(i); }
    replaceSync(text) {
        if (this[own].node) refuse("Only for sheets that a script has made", "NotAllowedError");
        this[own].rules = ruleList();
        this[own].rules.push(...listOf(String(text), this, null).filter(r => !(r instanceof CSSImportRule)));
        this[own].changed = true;
        edited(this);
    }
    async replace(text) { this.replaceSync(text); return this; }
}
listed(CSSStyleSheet, "ownerRule cssRules rules insertRule deleteRule addRule removeRule replaceSync replace");

const sheets = new WeakMap();                    // element -> its sheet
/** The sheet of a <style> or <link>, or null. */
function sheetOf(node) {
    const link = node.localName === "link", old = sheets.get(node);
    if (old && old[own].seen === at()) return old;
    if (!node.isConnected) return null;
    if (!/^(?:text\/css)?$/i.test((node.getAttribute("type") ?? "").trim())) return null;
    let href = null, text;
    if (link) {
        if (!node.relList.contains("stylesheet") || node.hasAttribute("disabled") || !node.href) return null;
        href = node.href;
        if (old && old[own].href === href) { old[own].seen = at(); return old; }
        text = host(TEXT, node[id]);
        if (text === -1) return null;                                // it has not come (yet)
        if (typeof text === "number" || new URL(href).origin !== new URL(document.URL).origin) text = null;
    } else {
        text = node.textContent;
        if (old && old[own].text === text) { old[own].seen = at(); return old; }
    }
    if (old) dirty.delete(old);
    const sheet = new CSSStyleSheet(token, node, href, text);
    sheet[own].seen = at();
    sheets.set(node, sheet);
    return sheet;
}
let all = null, allAt = 0;
function documentSheets(d) {
    if (d !== document) return Object.assign([], {item: () => null});
    if (!all || allAt !== at()) {
        all = select(d, "style, link[rel]", false).map(sheetOf).filter(Boolean);
        Object.defineProperty(all, "item", {value: i => all[i] ?? null});
        allAt = at();
    }
    return all;
}

// ---- sheets that scripts give the document ----
let adopted = [];
const watched = new Proxy([], {
    get: (_, k) => Reflect.get(adopted, k),
    has: (_, k) => k in adopted,
    set(_, k, v) {
        if (k !== "length") fits(v);
        adopted[k] = v;
        dirty.add(document); changed();
        return true;
    },
    deleteProperty: (_, k) => delete adopted[k],
    ownKeys: () => Reflect.ownKeys(adopted),
    getOwnPropertyDescriptor: (_, k) => { const d = Reflect.getOwnPropertyDescriptor(adopted, k); if (d && k !== "length") d.configurable = true; return d; },
});
function fits(s) {
    if (!(s instanceof CSSStyleSheet)) throw new TypeError("not a CSSStyleSheet");
    if (s[own].node) refuse("Only sheets that a script has made", "NotAllowedError");
}
const textOf = sheet => {
    const s = sheet[own], text = s.disabled ? "" : (s.rules ?? open(sheet)).map(whole).join("\n");
    return s.medium && text ? `@media ${s.medium}{${text}}` : text;
};
function flush() {
    for (const one of dirty) {
        if (one === document) host(SHEET, 0, 1, 0, adopted.filter(Boolean).map(textOf).join("\n"));
        else if (one[own].disabled || one[own].changed) host(SHEET, one[own].node[id], 1, 0, textOf(one));
        else host(SHEET, one[own].node[id], 0);
    }
    dirty.clear();
}
class StyleSheetList { constructor(t) { illegal(t); } static [Symbol.hasInstance](v) { return Array.isArray(v); } }
class CSSRuleList { constructor(t) { illegal(t); } static [Symbol.hasInstance](v) { return Array.isArray(v); } }
return {StyleSheet, CSSStyleSheet, StyleSheetList, CSSRuleList, MediaList, CSSRule, CSSGroupingRule, CSSConditionRule, CSSStyleRule, CSSMediaRule, CSSSupportsRule,
    CSSContainerRule, CSSLayerBlockRule, CSSLayerStatementRule, CSSImportRule, CSSNamespaceRule, CSSKeyframesRule, CSSKeyframeRule, CSSFontFaceRule, CSSPageRule, CSSPropertyRule,
    sheetOf, documentSheets, flush,
    adopted: () => watched,
    adopt(list) { const next = [...list]; next.forEach(fits); adopted = next; dirty.add(document); changed(); },
};
})
