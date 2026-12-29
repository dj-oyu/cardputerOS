// Forms and the keyboard for scripts, a part of page.js: the interfaces of controls, the focus, key and input events,
// validation and submitting. What is in the controls belongs to the renderer (blood/forms.blood), and lib/web/forms.c does the
// same default actions for pages without scripts.
(tools => {
"use strict";
const {host, id, wrap, refuse, define, plain, tags, handlerProperties, Event, MouseEvent, Element, HTMLElement, SVGElement, Document} = tools;
const {KeyboardEvent, FocusEvent, InputEvent} = tools.events;
// Numbers of forms.blood.
const [INFO, VALUE, PUT, CHECK, PICK, OPTIONS, FOCUS, STATE, SELECT, SELECTED, EDIT, POINT, RELATED, ELEMENTS, DATA, VALID] = Array.from({length: 16}, (_, i) => 32 + i);
const [NONE, TEXT, AREA, BOX, RADIO, CHOICE, SUBMIT, RESET, BUTTON, HIDDEN, FILE, RANGE, DATE, FORM, LINK] = Array.from({length: 15}, (_, i) => i);
const CHECKED = 0x100, DISABLED = 0x200, READONLY = 0x400, MULTIPLE = 0x800, FOCUSABLE = 0x1000;
const [E_INSERT, E_BACK, E_DELETE, E_LEFT, E_RIGHT, E_HOME, E_END, E_UP, E_DOWN, E_ALL, E_STEP_UP, E_STEP_DOWN] = Array.from({length: 12}, (_, i) => i);
const KEEP = 256;
const R_FORM = 0, R_DEFAULT = 2, R_NEXT = 3, R_BEFORE = 4, R_LABELLED = 5;
// js.c
const WANT = 120, TO_APP = 121, SEND = 122, ASK = 123, TYPED = 124, SAY = 105, GO = 103;
const info = e => host(INFO, e[id]), kind = e => info(e) & 255;
const user = (e, more) => Object.assign(e, {isTrusted: true}, more);
const bubbling = {bubbles: true};
const told = (e, type) => e.dispatchEvent(user(new Event(type, bubbling)));

// ---- the focus ----
const active = () => { const n = host(STATE); return n >= 0 ? wrap(n) : null; };
function lose(to) {
    const old = active();
    if (!old) return;
    if (host(FOCUS, -1) & 1) told(old, "change");
    left(old, to);
}
function left(old, to) {
    old.dispatchEvent(user(new FocusEvent("blur", {relatedTarget: to})));
    old.dispatchEvent(user(new FocusEvent("focusout", {relatedTarget: to, bubbles: true})));
}
function got(e, old) {
    e.dispatchEvent(user(new FocusEvent("focus", {relatedTarget: old})));
    if (active() === e) e.dispatchEvent(user(new FocusEvent("focusin", {relatedTarget: old, bubbles: true})));
}
function focus(e, how = 0) {
    if (!(info(e) & FOCUSABLE)) return false;
    const old = active();
    if (old === e) return true;
    lose(e);
    if (active() || host(FOCUS, e[id], how) < 0) return false;
    got(e, old);
    return true;
}
for (const C of [HTMLElement, SVGElement]) Object.assign(C.prototype, {
    focus() { focus(this); },
    blur() { if (active() === this) lose(null); },
});
Object.defineProperty(Document.prototype, "activeElement", {configurable: true, get() { return active() ?? this.body ?? this.documentElement; }});
Object.defineProperty(HTMLElement.prototype, "tabIndex", {configurable: true,
    get() { const v = parseInt(this.getAttribute("tabindex"), 10); return isNaN(v) ? info(this) & FOCUSABLE ? 0 : -1 : v; },
    set(v) { this.setAttribute("tabindex", v | 0); }});

// ---- attributes as properties ----
const text = (C, ...names) => {
    for (const entry of names) {
        const [name, attribute = name.toLowerCase(), missing = ""] = entry.split(":");
        Object.defineProperty(C.prototype, name, {configurable: true, enumerable: true,
            get() { return this.getAttribute(attribute) ?? missing; }, set(v) { this.setAttribute(attribute, v); }});
    }
};
const flag = (C, ...names) => {
    for (const name of names)
        Object.defineProperty(C.prototype, name, {configurable: true, enumerable: true,
            get() { return this.hasAttribute(name); }, set(v) { this.toggleAttribute(name, !!v); }});
};
const number = (C, name, missing, least = 0) => Object.defineProperty(C.prototype, name, {configurable: true, enumerable: true,
    get() { const v = parseInt(this.getAttribute(name), 10); return v >= least && v < 2 ** 31 ? v : missing; },
    set(v) { if ((v |= 0) < least) refuse("Too small", "IndexSizeError"); this.setAttribute(name, v); }});
const one = (C, name, values, missing, invalid = missing) => Object.defineProperty(C.prototype, name, {configurable: true, enumerable: true,
    get() { const v = this.getAttribute(name)?.toLowerCase(); return v === undefined ? missing : values.includes(v) ? v : invalid; },
    set(v) { this.setAttribute(name, v); }});
const address = (C, name) => Object.defineProperty(C.prototype, name, {configurable: true, enumerable: true,
    get() { const v = this.getAttribute(name); if (!v) return document.URL; try { return new URL(v, document.baseURI).href; } catch { return v; } },
    set(v) { this.setAttribute(name, v); }});
const getters = (C, all) => { for (const k in all) Object.defineProperty(C.prototype, k, {configurable: true, enumerable: true, get: all[k]}); };
const props = (C, all) => Object.defineProperties(C.prototype, Object.getOwnPropertyDescriptors(all));
const TYPES = "text search email url tel number password checkbox radio submit reset button hidden file image range color date time month week datetime-local".split(" ");
const METHODS = ["get", "post", "dialog"], CODES = ["application/x-www-form-urlencoded", "multipart/form-data", "text/plain"];

const {Input, TextArea, Select, Option, Button, Form, Label} = plain;
for (const [name, of = name.toLowerCase()] of [["FieldSet"], ["OptGroup"], ["DataList"], ["Output"], ["Legend"]])
    tags[of] = plain[name] = {[name]: class extends HTMLElement {}}[name];
const {FieldSet, OptGroup, DataList, Output} = plain;
for (const name of ["FieldSet", "OptGroup", "DataList", "Output", "Legend"]) {
    Object.defineProperty(plain[name], "name", {value: `HTML${name}Element`});
    define(`HTML${name}Element`, plain[name]);
}
const collection = found => {
    found.item = i => found[i] ?? null;
    found.namedItem = name => named(found, String(name));
    for (const e of found) for (const name of [e.getAttribute("name"), e.getAttribute("id")])
        if (name && !(name in found)) Object.defineProperty(found, name, {configurable: true, get: () => named(found, name)});
    return found;
};
function named(found, name) {
    const all = found.filter(e => e.getAttribute("id") === name || e.getAttribute("name") === name);
    if (all.length < 2) return all[0] ?? null;
    all.item = i => all[i] ?? null;
    return Object.defineProperty(all, "value", {
        get: () => all.find(e => e.type === "radio" && e.checked)?.value ?? "",
        set(v) { const e = all.find(e => e.type === "radio" && e.value === String(v)); if (e) e.checked = true; }});
}
const related = (e, what) => wrap(host(RELATED, e[id], what));
const formOf = {form() { return related(this, R_FORM); }};
for (const C of [Input, TextArea, Select, Button, FieldSet, Output]) {
    getters(C, {...formOf, labels() { return document.querySelectorAll("label").filter(l => l.control === this); }});
    text(C, "name");
}
for (const C of [Input, TextArea, Select, Button, FieldSet, Option, OptGroup]) flag(C, "disabled");
for (const C of [Input, TextArea]) {
    flag(C, "required");
    text(C, "placeholder", "autocomplete", "inputMode", "dirName");
    number(C, "maxLength", -1);
    number(C, "minLength", -1);
    Object.defineProperty(C.prototype, "readOnly", {configurable: true, get() { return this.hasAttribute("readonly"); }, set(v) { this.toggleAttribute("readonly", !!v); }});
}
for (const C of [Input, Button]) {
    address(C, "formAction");
    one(C, "formMethod", METHODS, "", "get");
    one(C, "formEnctype", CODES, "", CODES[0]);
    text(C, "formTarget");
    flag(C, "formNoValidate");
}
for (const C of [HTMLElement]) flag(C, "autofocus");
one(Input, "type", TYPES, "text");
one(Button, "type", ["submit", "reset", "button"], "submit");
getters(TextArea, {type: () => "textarea", textLength() { return this.value.length; }});
getters(Select, {type() { return this.multiple ? "select-multiple" : "select-one"; }});
getters(FieldSet, {type: () => "fieldset", elements() { return collection(this.querySelectorAll("button, fieldset, input, output, select, textarea")); }});
getters(Output, {type: () => "output"});
props(Output, {get value() { return this.textContent; }, set value(v) { this.textContent = v; }});
text(Input, "min", "max", "step", "pattern", "accept", "alt");
flag(Input, "multiple");
flag(Select, "multiple", "required");
number(Input, "size", 20, 1);
number(Select, "size", 0);
number(TextArea, "cols", 20, 1);
number(TextArea, "rows", 2, 1);
text(TextArea, "wrap");
text(OptGroup, "label");
getters(DataList, {options() { return collection(this.querySelectorAll("option")); }});
Object.defineProperty(Label.prototype, "htmlFor", {configurable: true, get() { return this.getAttribute("for") ?? ""; }, set(v) { this.setAttribute("for", v); }});
getters(Label, {control() { return related(this, R_LABELLED); }, form() { return this.control?.form ?? null; }});

// ---- values ----
const own = e => { const k = kind(e); return k === TEXT || k === RANGE || k === DATE; };
const put = (e, v) => { if (host(PUT, e[id], 0, 0, v) === -4) refuse("The value is too long", "QuotaExceededError"); };
const amount = e => { const v = e.value; return v !== "" && /^(number|range)$/.test(e.type) ? +v : NaN; };
function by(e, n, sign) {
    if (!/^(number|range)$/.test(e.type) || e.step.toLowerCase() === "any") refuse("It has no steps", "InvalidStateError");
    for (let i = Math.min(Math.abs(n | 0), 10000); i > 0; i--) if (host(EDIT, e[id], (n < 0) === (sign < 0) ? E_STEP_UP : E_STEP_DOWN) !== 1) return;
}
props(Input, {
    get value() { const k = kind(this); return k === FILE ? "" : host(VALUE, this[id]); },
    set value(v) {
        v = v === null ? "" : String(v);
        if (kind(this) === FILE) { if (v) refuse("Only the user chooses files", "InvalidStateError"); return; }
        if (own(this)) put(this, v); else this.setAttribute("value", v);
    },
    get defaultValue() { return this.getAttribute("value") ?? ""; },
    set defaultValue(v) { this.setAttribute("value", v); },
    get checked() { return (info(this) & CHECKED) !== 0 || (!/^(checkbox|radio)$/.test(this.type) && this.hasAttribute("checked")); },
    set checked(v) { if (host(CHECK, this[id], v ? 1 : 0) < 0) this.toggleAttribute("checked", !!v); },
    get defaultChecked() { return this.hasAttribute("checked"); },
    set defaultChecked(v) { this.toggleAttribute("checked", !!v); },
    get valueAsNumber() { return amount(this); },
    set valueAsNumber(v) { if (!/^(number|range)$/.test(this.type)) refuse("Not a number", "InvalidStateError"); this.value = isNaN(v) ? "" : String(+v); },
    stepUp(n = 1) { by(this, n, 1); },
    stepDown(n = 1) { by(this, n, -1); },
    get files() { return this.type === "file" ? Object.assign([], {item: () => null}) : null; },
    get list() { const l = document.getElementById(this.getAttribute("list") ?? ""); return l instanceof DataList ? l : null; },
});
Input.prototype.indeterminate = false;
props(TextArea, {
    get value() { return host(VALUE, this[id]); },
    set value(v) { put(this, v === null ? "" : String(v)); },
    get defaultValue() { return this.textContent; },
    set defaultValue(v) { this.textContent = v; },
});
props(Button, {get value() { return this.getAttribute("value") ?? ""; }, set value(v) { this.setAttribute("value", v); }});

const range = e => e.localName === "textarea" || /^(text|search|url|tel|password)$/.test(e.type) ? host(SELECTED, e[id]).split(" ").map(Number) : null;
const selecting = {
    get selectionStart() { return range(this)?.[0] ?? null; },
    set selectionStart(v) { const r = range(this) ?? refuse("It has no selection", "InvalidStateError"); this.setSelectionRange(v, Math.max(v, r[1])); },
    get selectionEnd() { return range(this)?.[1] ?? null; },
    set selectionEnd(v) { const r = range(this) ?? refuse("It has no selection", "InvalidStateError"); this.setSelectionRange(Math.min(r[0], v), v); },
    get selectionDirection() { return range(this) ? "none" : null; },
    set selectionDirection(_) {},
    setSelectionRange(from, to) {
        if (arguments.length < 2) throw new TypeError("setSelectionRange needs a start and an end");
        if (!range(this)) refuse("It has no selection", "InvalidStateError");
        const at = v => Math.max(0, Math.min(v === null ? 0 : v >>> 0, 0x7fffffff));
        host(SELECT, this[id], at(from), at(to));
    },
    setRangeText(s, from, to, mode = "preserve") {
        const r = range(this) ?? refuse("It has no selection", "InvalidStateError"), v = this.value;
        if (from === undefined) [from, to] = r;
        if (from > to) refuse("The start is behind the end", "IndexSizeError");
        from = Math.min(from, v.length); to = Math.min(to, v.length); s = String(s);
        put(this, v.slice(0, from) + s + v.slice(to));
        const end = from + s.length, move = at => at > to ? at + s.length - (to - from) : at > from ? from : at;
        const [a, b] = mode === "select" ? [from, end] : mode === "start" ? [from, from] : mode === "end" ? [end, end] : [move(r[0]), r[1] > to ? move(r[1]) : r[1] > from ? end : r[1]];
        host(SELECT, this[id], a, b);
    },
    select() { if (host(SELECT, this[id], 0, 0x7fffffff) >= 0) told(this, "select"); },
};
props(Input, selecting);
props(TextArea, selecting);

// ---- choices ----
const choices = s => host(OPTIONS, s[id]).split("\n").slice(0, -1).map(l => { const [n, on, off] = l.split(" ", 3); return {e: wrap(+n), on: on === "1", off: off === "1"}; });
const ownerOf = o => { const p = o.parentNode; return p instanceof Select ? p : p instanceof OptGroup && p.parentNode instanceof Select ? p.parentNode : null; };
props(Select, {
    get options() {
        const s = this, all = collection(choices(s).map(c => c.e));
        Object.defineProperty(all, "selectedIndex", {get: () => s.selectedIndex, set(v) { s.selectedIndex = v; }});
        all.add = (o, before) => s.add(o, before);
        all.remove = i => s.remove(i);
        return all;
    },
    get length() { return choices(this).length; },
    set length(n) { for (const c of choices(this).slice(n)) c.e.remove(); },
    get selectedOptions() { return collection(choices(this).filter(c => c.on).map(c => c.e)); },
    get selectedIndex() { return choices(this).findIndex(c => c.on); },
    set selectedIndex(v) { host(PICK, this[id], Number.isInteger(+v) && +v >= 0 ? +v : -1, 0); },
    get value() { return host(VALUE, this[id]); },
    set value(v) { v = String(v); host(PICK, this[id], choices(this).findIndex(c => c.e.value === v), 0); },
    item(i) { return this.options[i] ?? null; },
    namedItem(name) { return this.options.namedItem(name); },
    add(o, before = null) {
        const at = typeof before === "number" ? this.options[before] ?? null : before;
        (at?.parentNode ?? this).insertBefore(o, at);
    },
    remove(i) { if (i === undefined) Element.prototype.remove.call(this); else this.options[i]?.remove(); },
    [Symbol.iterator]() { return this.options[Symbol.iterator](); },
});
props(Option, {
    get value() { return this.getAttribute("value") ?? this.text; },
    set value(v) { this.setAttribute("value", v); },
    get text() { return this.textContent.trim().replace(/[\t\n\f\r ]+/g, " "); },
    set text(v) { this.textContent = v; },
    get label() { return this.getAttribute("label") || this.text; },
    set label(v) { this.setAttribute("label", v); },
    get defaultSelected() { return this.hasAttribute("selected"); },
    set defaultSelected(v) { this.toggleAttribute("selected", !!v); },
    get index() { const s = ownerOf(this); return s ? choices(s).findIndex(c => c.e === this) : 0; },
    get form() { return ownerOf(this)?.form ?? null; },
    get selected() { const s = ownerOf(this); return s ? choices(s).some(c => c.on && c.e === this) : (info(this) & CHECKED) !== 0; },
    set selected(v) {
        const s = ownerOf(this);
        if (!s) { host(CHECK, this[id], v ? 1 : 0); return; }
        const all = choices(s), i = all.findIndex(c => c.e === this);
        if (v) host(PICK, s[id], i, s.multiple ? 1 : 0);
        else if (s.multiple) host(PICK, s[id], i, 2);
        else if (all[i]?.on) host(PICK, s[id], all.findIndex(c => !c.off), 0);
    },
});
define("Option", function (label = "", value, chosen = false, selected = false) {
    const o = document.createElement("option");
    if (label !== "") o.textContent = label;
    if (value !== undefined) o.setAttribute("value", value);
    if (chosen) o.setAttribute("selected", "");
    if (selected !== chosen) o.selected = selected;
    return o;
});
globalThis.Option.prototype = Option.prototype;

// ---- is it filled in as the page asks? ----
const FLAGS = ["valueMissing", "typeMismatch", "patternMismatch", "tooLong", "tooShort", "rangeUnderflow", "rangeOverflow", "stepMismatch", "badInput", "customError"];
const NEVER = 1024;
class ValidityState {}
define("ValidityState", ValidityState);
function problem(e) {
    const [, n, why] = /^(\d+) ([^]*)$/.exec(host(VALID, e[id], 2)) ?? [0, 0, ""];
    let flags = +n, say = why;
    if (e instanceof Input && !(flags & NEVER) && /^(text|search|url|tel|email|password)$/.test(e.type) && e.hasAttribute("pattern")) {
        const v = e.value;
        let ok = true;
        if (v) for (const x of e.type === "email" && e.multiple ? v.split(",") : [v]) try {
            ok &&= new RegExp(`^(?:${e.pattern})$`, "u").test(x);
        } catch {}
        if (!ok) { flags |= 4; say ||= "Please match the requested format." + (e.title ? " " + e.title : ""); }
    }
    return {flags, say};
}
const invalid = e => { const p = problem(e); return !(p.flags & NEVER) && p.flags ? p : null; };
const validating = {
    get willValidate() { return !(problem(this).flags & NEVER); },
    get validity() {
        const {flags} = problem(this), v = new ValidityState();
        FLAGS.forEach((k, i) => { v[k] = !!(flags >> i & 1); });
        v.valid = !(flags & 1023);
        return v;
    },
    get validationMessage() { return invalid(this)?.say ?? ""; },
    setCustomValidity(s) { host(VALID, this[id], 1, 0, String(s)); },
    checkValidity() { return !invalid(this) || (this.dispatchEvent(user(new Event("invalid", {cancelable: true}))), false); },
    reportValidity() { return report([this]); },
};
// The first one that is wrong and has no handler of its own gets the focus, and the user reads why.
function report(all) {
    let fine = true, first = null;
    for (const e of all) {
        if (!invalid(e)) continue;
        fine = false;
        if (e.dispatchEvent(user(new Event("invalid", {cancelable: true})))) first ??= e;
    }
    if (first) {
        focus(first);
        const p = invalid(first);
        if (p) host(SAY, 0, 0, 0, p.say);
    }
    return fine;
}
for (const C of [Input, TextArea, Select, Button, FieldSet, Output]) props(C, validating);
for (const C of [FieldSet, Output]) props(C, {get willValidate() { return false; }, checkValidity: () => true, reportValidity: () => true});

// ---- forms ----
class SubmitEvent extends Event { constructor(type, init) { super(type, init); this.submitter = init?.submitter ?? null; } }
class FormDataEvent extends Event { constructor(type, init) { super(type, init); this.formData = init?.formData; } }
define("SubmitEvent", SubmitEvent);
define("FormDataEvent", FormDataEvent);
const Plain = globalThis.FormData;
const unescape = s => decodeURIComponent(s.replaceAll("+", " "));
function dataOf(form, submitter) {
    const d = new Plain(), all = host(DATA, form[id], submitter?.[id] ?? -1);
    if (typeof all !== "string") refuse("The form has too much in it", "QuotaExceededError");
    if (all) for (const part of all.split("&")) {
        const file = part[0] === "!", i = part.indexOf("=");
        const name = unescape(part.slice(file ? 1 : 0, i));
        if (file) d.append(name, new File([], "", {type: "application/octet-stream"})); else d.append(name, unescape(part.slice(i + 1)));
    }
    form.dispatchEvent(user(new FormDataEvent("formdata", {bubbles: true, formData: d})));
    return d;
}
define("FormData", function FormData(form, submitter = null) {
    if (!new.target) throw new TypeError("Use new");
    if (form === undefined) return new Plain();
    if (!(form instanceof Form)) throw new TypeError("not a form");
    if (submitter) belongs(form, submitter);
    return dataOf(form, submitter);
});
globalThis.FormData.prototype = Plain.prototype;
Object.defineProperty(Plain.prototype, "constructor", {value: globalThis.FormData, writable: true, configurable: true});
function belongs(form, submitter) {
    if (!(submitter instanceof HTMLElement) || kind(submitter) !== SUBMIT) throw new TypeError("not a submit button");
    if (submitter.form !== form) refuse("It is of another form", "NotFoundError");
}
const escape = s => encodeURIComponent(String(s).toWellFormed()).replaceAll("!", "%21");
function send(form, submitter) {
    if (!form.isConnected) return;
    const parts = [];
    for (const [k, v] of dataOf(form, submitter)) parts.push(typeof v === "string" ? `${escape(k)}=${escape(v)}` : `!${escape(k)}=`);
    if ((submitter?.formMethod || form.method) === "dialog") {
        const d = form.closest("dialog");
        if (d) { d.removeAttribute("open"); d.returnValue = submitter?.value ?? ""; d.dispatchEvent(new Event("close")); }
        return;
    }
    const r = host(SEND, form[id], submitter?.[id] ?? -1, 0, parts.join("&"));
    if (r === -4) host(SAY, 0, 0, 0, "The form is too large to send.");
}
const sending = new Set();                                            // submit() and the like in their own handlers
const clearing = new WeakSet();
function submit(form, submitter) {
    if (!form.isConnected || sending.has(form)) return;
    sending.add(form);
    try {
        if (!form.noValidate && !submitter?.formNoValidate && !report(form.elements)) return;
        if (form.dispatchEvent(user(new SubmitEvent("submit", {bubbles: true, cancelable: true, submitter})))) send(form, submitter);
    } finally { sending.delete(form); }
}
address(Form, "action");
one(Form, "method", METHODS, "get");
one(Form, "enctype", CODES, CODES[0]);
one(Form, "encoding", CODES, CODES[0]);
text(Form, "target", "autocomplete::on", "acceptCharset:accept-charset");
flag(Form, "noValidate");
props(Form, {
    get elements() {
        const all = host(ELEMENTS, this[id]).split(" ").slice(0, -1).map(n => wrap(+n)).filter(e => e.getAttribute("type")?.toLowerCase() !== "image" || e.localName !== "input");
        return collection(all);
    },
    get length() { return this.elements.length; },
    submit() { send(this, null); },
    requestSubmit(submitter = null) { if (submitter) belongs(this, submitter); submit(this, submitter); },
    reset() {
        if (clearing.has(this)) return;
        clearing.add(this);
        try { if (this.dispatchEvent(user(new Event("reset", {bubbles: true, cancelable: true})))) host(PUT, this[id], 2); }
        finally { clearing.delete(this); }
    },
    checkValidity() { return this.elements.map(e => e.checkValidity()).every(Boolean); },
    reportValidity() { return report(this.elements); },
    [Symbol.iterator]() { return this.elements[Symbol.iterator](); },
});
// form.NAME and form[0]: looked for after everything that forms have.
Object.setPrototypeOf(Form.prototype, new Proxy(Object.create(HTMLElement.prototype), {get(t, k, self) {
    if (typeof k === "symbol" || k in t || !(self instanceof Form) || self === Form.prototype) return Reflect.get(t, k, self);
    return /^\d+$/.test(k) ? self.elements[k] : named(self.elements, k) ?? undefined;
}}));
Object.defineProperty(Document.prototype, "forms", {configurable: true, get() { return collection(this.querySelectorAll("form")); }});
handlerProperties(Element.prototype, ["reset", "invalid", "beforeinput", "focusin", "focusout", "keypress", "select", "formdata", "cancel", "close"]);

// ---- presses ----
// What a press on `target` does to a control, before and after the event: {act, undo}; null: nothing of ours.
function activation(target) {
    const e = target.nodeType === 1 ? target.closest("a[href], summary, button, input, select, textarea, label") : null;
    if (!e) return null;
    if (e.localName === "label") return {act(from) {
        const c = e.control;
        if (!c || info(c) & DISABLED) return;
        if (from.isTrusted) focus(c, 1);
        press(c, user(new MouseEvent("click", {bubbles: true, cancelable: true, composed: true, detail: 1}), {isTrusted: from.isTrusted}));
    }};
    const i = info(e), k = i & 255;
    if (/^(a|summary)$/.test(e.localName)) return null;
    if (k === BOX) {
        const old = (i & CHECKED) !== 0, unsure = e.indeterminate;
        host(CHECK, e[id], old ? 0 : 1);
        e.indeterminate = false;
        return {undo() { host(CHECK, e[id], old ? 1 : 0); e.indeterminate = unsure; }, act: () => changed(e)};
    }
    if (k === RADIO) {
        const name = e.name, old = i & CHECKED ? e : name ? document.getElementsByName(name).find(o => o !== e && o.type === "radio" && o.checked && o.form === e.form) : null;
        host(CHECK, e[id], 1);
        return {undo() { if (old) host(CHECK, old[id], 1); else host(CHECK, e[id], 0); }, act: () => { if (old !== e) changed(e); }};
    }
    return {act(from) {
        const form = e.form;
        if (k === SUBMIT) { if (form) submit(form, e); }
        else if (k === RESET) form?.reset();
        else if (k === FILE) host(SAY, 0, 0, 0, "This browser cannot send files.");
        else if ((k === CHOICE || k === DATE) && from.isTrusted && !(k === DATE && i & READONLY)) host(ASK, e[id]);
    }};
}
const changed = e => { if (e.isConnected) { told(e, "input"); told(e, "change"); } };
/** A click event and what follows from it. False: a handler objected. */
function press(target, event) {
    const e = target.nodeType === 1 ? target.closest("button, input, select, textarea") : null;
    if (e && info(e) & DISABLED) return false;
    const does = activation(target);
    if (!target.dispatchEvent(event)) { does?.undo?.(); return false; }
    does?.act(event);
    if (!does) tools.follow(target);
    return true;
}
/** The button goes down on something: x, y on the screen, or by a key. */
function pointed(target, x, y, key) {
    let e = target;
    while (e && !(e.nodeType === 1 && info(e) & FOCUSABLE)) e = e.parentNode;
    if (!e) { if (target.closest?.("label")) return; lose(null); return; }
    const k = kind(e);
    if (!focus(e, key ? 0 : 1)) return;
    if (key) { if (k === TEXT || k === AREA) host(EDIT, e[id], E_END); return; }
    const old = k === RANGE ? e.value : "";
    if (k === TEXT || k === AREA || k === RANGE) host(POINT, e[id], x + scrollX, y + scrollY);
    if (k === RANGE && e.value !== old) changed(e);
}
HTMLElement.prototype.click = function () { press(this, new MouseEvent("click", {bubbles: true, cancelable: true, composed: true, detail: 0})); };

// ---- keys ----
// Linux key codes, as in include/cz/keys.h: [code, key without a character, keyCode].
const KEYS = new Map();
[..."1234567890"].forEach((c, i) => KEYS.set(2 + i, ["Digit" + c, "", c.charCodeAt(0)]));
for (const [at, row] of [[16, "QWERTYUIOP"], [30, "ASDFGHJKL"], [44, "ZXCVBNM"]]) [...row].forEach((c, i) => KEYS.set(at + i, ["Key" + c, "", c.charCodeAt(0)]));
for (let i = 1; i <= 12; i++) KEYS.set(i < 11 ? 58 + i : 76 + i, ["F" + i, "F" + i, 111 + i]);
for (const [n, code, key, old] of [[1, "Escape", "Escape", 27], [12, "Minus", "", 189], [13, "Equal", "", 187], [14, "Backspace", "Backspace", 8], [15, "Tab", "Tab", 9],
    [26, "BracketLeft", "", 219], [27, "BracketRight", "", 221], [28, "Enter", "Enter", 13], [29, "ControlLeft", "Control", 17], [39, "Semicolon", "", 186], [40, "Quote", "", 222],
    [41, "Backquote", "", 192], [42, "ShiftLeft", "Shift", 16], [43, "Backslash", "", 220], [51, "Comma", "", 188], [52, "Period", "", 190], [53, "Slash", "", 191],
    [54, "ShiftRight", "Shift", 16], [56, "AltLeft", "Alt", 18], [57, "Space", " ", 32], [96, "NumpadEnter", "Enter", 13], [97, "ControlRight", "Control", 17],
    [100, "AltRight", "Alt", 18], [102, "Home", "Home", 36], [103, "ArrowUp", "ArrowUp", 38], [104, "PageUp", "PageUp", 33], [105, "ArrowLeft", "ArrowLeft", 37],
    [106, "ArrowRight", "ArrowRight", 39], [107, "End", "End", 35], [108, "ArrowDown", "ArrowDown", 40], [109, "PageDown", "PageDown", 34], [110, "Insert", "Insert", 45],
    [111, "Delete", "Delete", 46]]) KEYS.set(n, [code, key, old]);
const RELEASED = 0, REPEAT = 2;
const listening = new Set();
let wants = 0;
/** A handler for this type of event has come. */
function listen(type) {
    const now = wants | (type === "keyup" ? 2 : 1);
    if (now !== wants) host(WANT, wants = now);
}
const typing = (e, inputType, data) => e.dispatchEvent(user(new InputEvent("beforeinput", {bubbles: true, cancelable: true, composed: true, inputType, data})));
function edit(e, inputType, data, how, text = "") {
    if (info(e) & DISABLED || !typing(e, inputType, data)) return;
    const r = host(EDIT, e[id], how, 0, text);
    if (r === 1) e.dispatchEvent(user(new InputEvent("input", {bubbles: true, composed: true, inputType, data})));
    if (r === -4) host(SAY, 0, 0, 0, "The text is too long.");
}
function insert(e, text) {
    if (kind(e) === TEXT) text = text.replace(/[\r\n]/g, "");
    if (text) edit(e, "insertText", text, E_INSERT, text);
}
// Enter in a field. The value counts as changed now.
function implicitly(e) {
    if (host(FOCUS, e[id]) & 1) told(e, "change");
    const form = e.form;
    if (!form) return;
    const n = host(RELATED, form[id], R_DEFAULT);
    if (n >= 0) press(wrap(n), user(new MouseEvent("click", {bubbles: true, cancelable: true, composed: true})));
    else if (n === -1) submit(form, null);
}
function tab(back) {
    const from = active(), what = back ? R_BEFORE : R_NEXT;
    let n = host(RELATED, from?.[id] ?? -1, what);
    if (n < 0 && from) n = host(RELATED, -1, what);
    const e = wrap(n);
    if (e && focus(e) && active() === e && (kind(e) === TEXT)) host(EDIT, e[id], E_ALL);
}
const MOVES = {ArrowLeft: E_LEFT, ArrowRight: E_RIGHT, Home: E_HOME, End: E_END, ArrowUp: E_UP, ArrowDown: E_DOWN};
// False: the key is for the app.
function acts(e, event) {
    const {key, shiftKey, ctrlKey, altKey} = event, k = e ? kind(e) : NONE;
    if (key === "Tab") { tab(shiftKey); return true; }
    if (!e) return false;
    const click = () => press(e, user(new MouseEvent("click", {bubbles: true, cancelable: true, composed: true})));
    if (k === TEXT || k === AREA) {
        if (ctrlKey || altKey) { if (key.toLowerCase() === "a") host(EDIT, e[id], E_ALL); return key.length === 1; }
        if (key === "Enter") { if (k === TEXT) implicitly(e); else edit(e, "insertLineBreak", null, E_INSERT, "\n"); return true; }
        if (key === "Backspace") edit(e, "deleteContentBackward", null, E_BACK);
        else if (key === "Delete") edit(e, "deleteContentForward", null, E_DELETE);
        else if (k === TEXT && e.type === "number" && (key === "ArrowUp" || key === "ArrowDown")) step(e, key === "ArrowDown");
        else if (key in MOVES) host(EDIT, e[id], MOVES[key] | (shiftKey ? KEEP : 0));
        else if (key.length > 2) return false;
        else insert(e, key);
        return true;
    }
    if (ctrlKey || altKey) return false;
    if (key === "Enter" && (k === BOX || k === RADIO || k === RANGE)) { implicitly(e); return true; }
    if (key === " " && (k === NONE || k === RANGE) && !(e.localName === "summary")) return false;
    if (key === "Enter" || key === " ") { click(); return true; }
    const down = key === "ArrowDown" || key === "ArrowRight";
    if (!down && key !== "ArrowUp" && key !== "ArrowLeft") return false;
    if (k === CHOICE || k === RADIO || k === RANGE) { step(e, k === RANGE ? key === "ArrowDown" || key === "ArrowLeft" : down); return true; }
    return false;
}
function step(e, down) {
    if (kind(e) !== RADIO) { if (host(EDIT, e[id], down ? E_STEP_DOWN : E_STEP_UP) === 1) changed(e); return; }
    if (host(EDIT, e[id], down ? E_STEP_DOWN : E_STEP_UP) !== 1) return;
    const to = active();                                             // the renderer has moved it
    if (!to) return;
    left(e, to);
    got(to, e);
    to.dispatchEvent(user(new MouseEvent("click", {bubbles: true, cancelable: true, composed: true})));
    changed(to);
}
/** flags: CZ_MOD_* and 256 * CZ_KEY_RELEASED, _PRESSED, _REPEAT. */
function key(n, flags, ch) {
    const [code, name, old] = KEYS.get(n) ?? ["", "Unidentified", 0], action = flags >> 8;
    const init = {bubbles: true, cancelable: true, composed: true, code, key: name.length > 1 ? name : ch ? String.fromCodePoint(ch) : name || "Unidentified",
                  shiftKey: !!(flags & 1), ctrlKey: !!(flags & 2), altKey: !!(flags & 4), repeat: action === REPEAT};
    const make = (type, keyCode, charCode = 0) => user(new KeyboardEvent(type, init), {keyCode, charCode, which: keyCode});
    const at = active() ?? document.body ?? document.documentElement;
    if (action === RELEASED) { at.dispatchEvent(make("keyup", old)); return; }
    const event = make("keydown", old);
    if (!at.dispatchEvent(event) || n === 1) return;                 // Escape: the app has left the field already or does so next
    if ((ch || init.key === "Enter") && !init.ctrlKey && !init.altKey && !(active() ?? at).dispatchEvent(make("keypress", ch || 13, ch || 13))) return;
    if (!acts(active(), event)) host(TO_APP, n, flags & 255, action);
}
if (document.querySelector("[onkeydown], [onkeypress]")) listen("keydown");
if (document.querySelector("[onkeyup]")) listen("keyup");
return {
    press, pointed, listen,
    keyTypes: new Set(["keydown", "keyup", "keypress"]),
    /** What js.c's events 3 to 6 are. */
    event(what, value, x, y) {
        if (what === 3) key(value, x, y);
        else if (what === 4) { const e = wrap(value); if (e) changed(e); }
        else if (what === 5) { const text = host(TYPED), e = active(); if (e && text) insert(e, text); }
        else if (what === 6) lose(null);
    },
    loaded() { const e = document.querySelector("[autofocus]"); if (e && !active()) focus(e); },
};
})
