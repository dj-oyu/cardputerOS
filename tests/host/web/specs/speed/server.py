"""Scripts made here: /m/N.js, which imports the two after it, up to 40; /big.js?KB, one module as bundlers write them."""
import re

PART = """
class C%(n)d extends Base { #v = %(n)d; static of(v) { return new C%(n)d(v ?? {}); } constructor(o = {}) { super(o); this.o = o; }
 get value() { return this.#v; } set value(v) { this.#v = v | 0; }
 async load(e, {signal: t, ...n} = {}) { for (const i of e ?? []) { if (t?.aborted) break; try { await i(n); } catch (r) { this.last = r; } } return e?.length ?? 0; } }
const h%(n)d = (e, t, n = 0) => { let i = 0, r = []; for (i = 0; i < e.length; i++) { const s = e[i]; if (typeof s === "string" && s !== t) r.push(`${s}:${n}`); else if (s && s.type === %(n)d) return h%(n)d(s.items, t, n + 1); }
 switch (n) { case 0: return r.join(","); case 1: return r.length ? r[0] : null; default: return (r.sort((a, b) => a < b ? -1 : 1), r.map(e => e.slice(1)).filter(Boolean).join("")); } };
export function make%(n)d(e) { var t = Object.assign({id: %(n)d, name: "part-%(n)d", on: !0, list: [1, 2, %(n)d], re: /^a%(n)d[b-d]+$/i}, e), n = function (e) { return t.on && e in t ? t[e] : void 0; };
 return t.get = n, t.has = e => !!n(e), t.each = (e => { for (var i in t) Object.hasOwn(t, i) && e(i, t[i]); }), t; }
"""


def answer(h, path, query, body):
    if path == "/big.js":
        src = "class Base { constructor(o) { this.base = o; } }\n"
        n = 0
        while len(src) < int(query or 100) * 1024:
            src += PART % {"n": n}
            n += 1
        h.reply((src + f"export const parts = {n};\n").encode(), ctype="text/javascript")
        return True
    m = re.fullmatch(r"/m/(\d+)\.js", path)
    if not m:
        return False
    n = int(m.group(1))
    subs = [k for k in (2 * n, 2 * n + 1) if k <= 40]
    src = "".join(f"import {{sum as s{k}}} from './{k}.js';\n" for k in subs)
    src += "".join(f"export function f{i}(a, b) {{ const c = a * {i} + b; return c > 100 ? c - 100 : [c, a, b].map(x => x + {i}).reduce((x, y) => x + y, 0); }}\n"
                   for i in range(30))
    src += f"export const sum = {n}" + "".join(f" + s{k}" for k in subs) + ";\n"
    h.reply(src.encode(), ctype="text/javascript")
    return True
