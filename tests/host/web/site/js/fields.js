// Named property reads past a function's first 255 cache sites, and the heap
// cap (?objects, ?strings, ...). Says "fields: ok" or the first wrong value.
(function () {
    "use strict";
    var bad = null, count = 0;
    function same(name, got, want) {
        count++;
        if (bad === null && !Object.is(got, want)) bad = name + ": " + String(got) + ", expected " + String(want);
    }
    // 300 reads that use up the sites, then the reads under test.
    var pad = "";
    for (var i = 0; i < 300; i++) pad += "s += p.f" + (i % 7) + ";";
    function late(expression) {
        return new Function("o", "p", "var s = 0;" + pad + "return " + expression + ";");
    }
    var p = { f0: 1, f1: 1, f2: 1, f3: 1, f4: 1, f5: 1, f6: 1 };
    var x = late("o.x"), length = late("o.length"), sum = late("s + o.x + o.y"), call = late("o.name()");
    function each(o, want, name) { for (var i = 0; i < 4; i++) same(name, x(o, p), want); }

    each({ x: 1 }, 1, "own");
    each({ y: 0, x: 2 }, 2, "another shape");
    each({ y: 0 }, undefined, "missing");
    each([], undefined, "array");
    each("text", undefined, "string");
    each(5, undefined, "number");
    same("sum", sum({ x: 2, y: 3 }, p), 305);

    // Values and shapes that change.
    var o = { x: 1 };
    for (i = 0; i < 20; i++) { o.x = i; same("written", x(o, p), i); }
    o.z = 1; each(o, 19, "after an addition");
    delete o.x; each(o, undefined, "deleted");
    o.x = "again"; each(o, "again", "added again");
    Object.defineProperty(o, "x", { get: function () { return "got"; }, configurable: true });
    each(o, "got", "accessor");
    Object.defineProperty(o, "x", { value: "plain", writable: true, configurable: true });
    each(o, "plain", "data again");

    // The prototype chain: found, shadowed, changed, replaced.
    var top = { x: "top" }, middle = Object.create(top), low = Object.create(middle);
    each(low, "top", "inherited");
    top.x = "top 2"; each(low, "top 2", "inherited, written");
    middle.x = "middle"; each(low, "middle", "shadowed");
    delete middle.x; each(low, "top 2", "uncovered");
    low.x = "low"; each(low, "low", "own over inherited");
    delete low.x; each(low, "top 2", "inherited again");
    Object.setPrototypeOf(middle, { x: "other" }); each(low, "other", "another prototype");
    Object.setPrototypeOf(low, null); each(low, undefined, "no prototype");

    // Exotic objects, throwing reads, lengths, methods.
    each(new Proxy({}, { get: function (t, k) { return "proxy " + String(k); } }), "proxy x", "proxy");
    var typed = new Uint8Array(3); typed.x = 7; each(typed, 7, "typed array");
    var thrown = 0;
    [null, undefined].forEach(function (v) { try { x(v, p); } catch (e) { thrown += e instanceof TypeError; } });
    same("null and undefined", thrown, 2);
    var list = [1, 2];
    for (i = 0; i < 4; i++) { same("array length", length(list, p), 2 + i); list.push(0); }
    same("string length", length("four", p), 4);
    same("own length", length({ length: "mine" }, p), "mine");
    same("function length", length(function (a, b) {}, p), 2);
    function Base() {} Base.prototype.name = function () { return "base"; };
    function Derived() {} Derived.prototype = Object.create(Base.prototype);
    var d = new Derived();
    same("method", call(d, p), "base"); same("method", call(d, p), "base");
    Derived.prototype.name = function () { return "derived"; };
    same("overridden method", call(d, p), "derived");

    // Many shapes, dictionaries and collections in between.
    for (var round = 0; round < (location.search ? 0 : 6); round++) {
        for (i = 0; i < 700; i++) {
            var many = {};
            many["k" + round + "_" + i] = i; many.x = i + round;
            if (i % 5 === 0) for (var j = 0; j < 40; j++) many["d" + j] = j;
            if (i % 10 === 0) delete many.d3;
            same("many shapes", x(many, p), i + round);
            same("many shapes", x(many, p), i + round);
        }
        var waste = [];
        for (i = 0; i < 20000; i++) waste.push({ x: i, s: "t" + i });
        same("after allocating", x(waste[19999], p), 19999);
    }

    // The heap cap must still end a script that allocates without bound, in
    // each way that memory can grow, and leave the engine usable.
    function full(name, grow) {
        if (location.search !== "?" + name) return;
        var error = null;
        try { grow(); } catch (e) { error = e; }
        same(name + " ends with an error", error !== null, true);
        same(name + ", then", x({ x: 3 }, p), 3);
    }
    full("objects", function () { for (var a = [];;) a.push({ x: a.length }); });
    full("strings", function () { for (var a = [], n = 0;; n++) a.push("item " + n); });
    full("shapes", function () { for (var a = [], n = 0;; n++) { var o = {}; o["q" + n] = 1; a.push(o); } });
    full("ropes", function () { for (var a = [], s = "0123456789abcdef";;) { s += s; a.push(s.charCodeAt(5), s); } });
    full("buffers", function () { for (var a = [];;) a.push(new Uint8Array(100000)); });
    console.log(bad === null ? "fields: ok (" + count + " checks)" : "fields: FAILED " + bad);
})();
