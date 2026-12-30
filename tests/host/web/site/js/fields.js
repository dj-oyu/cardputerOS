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

    // Names that nothing has, until something does. A read of its own for each
    // case, among the first sites and past them.
    function missing(read) {
        function fresh() { return read === "late" ? late("o.x") : new Function("o", "p", "return o.x;"); }
        function four(r, o, want, name) { for (var i = 0; i < 4; i++) same(read + " missing: " + name, r(o, p), want); }
        function Up() {} function Down() {} Down.prototype = Object.create(Up.prototype);
        var r = fresh(), a = new Down(), b = new Down();
        four(r, a, undefined, "at first");
        a.x = 1; four(r, a, 1, "own"); four(r, b, undefined, "the other object");
        Up.prototype.x = "up"; four(r, b, "up", "added far up"); four(r, a, 1, "own stays");
        delete Up.prototype.x; four(r, b, undefined, "deleted far up");
        Down.prototype.x = undefined; Up.prototype.x = 2; four(r, b, undefined, "undefined covers");
        delete Down.prototype.x; four(r, b, 2, "uncovered"); delete Up.prototype.x;
        four(r, b, undefined, "gone");
        Object.defineProperty(Down.prototype, "x", { get: function () { return this === b; }, configurable: true });
        four(r, b, true, "getter added"); delete Down.prototype.x; four(r, b, undefined, "getter deleted");
        Object.prototype.x = "root"; four(r, b, "root", "added to Object.prototype"); four(r, {}, "root", "plain object");
        delete Object.prototype.x; four(r, b, undefined, "gone from Object.prototype"); four(r, {}, undefined, "plain object");
        Object.setPrototypeOf(Up.prototype, { x: "new" }); four(r, b, "new", "another chain");
        Object.setPrototypeOf(Up.prototype, new Proxy({}, { get: function () { return "proxy"; } })); four(r, b, "proxy", "a proxy above");
        Object.setPrototypeOf(b, null); four(r, b, undefined, "no prototype"); b.x = 3; four(r, b, 3, "no prototype, own");
        // Objects with a table of their own.
        r = fresh(); var up = {}, table = Object.create(up);
        for (var i = 0; i < 200; i++) table["t" + i] = i;
        delete table.t5; four(r, table, undefined, "table");
        up.x = 4; four(r, table, 4, "table, added above"); table.x = 5; four(r, table, 5, "table, own");
        delete table.x; four(r, table, 4, "table, own deleted"); delete up.x; four(r, table, undefined, "table, gone");
        // Many shapes through one read.
        r = fresh();
        for (var k = 0; k < 3; k++) for (i = 0; i < 40; i++) {
            var m = new Down(); m["m" + i] = i;
            if (k === 1 && i % 3 === 0) m.x = i;
            same(read + " missing: many", r(m, p), k === 1 && i % 3 === 0 ? i : r(new Down(), p));
        }
        four(fresh(), "text", undefined, "a string"); four(fresh(), 5, undefined, "a number"); four(fresh(), [], undefined, "an array");
    }
    missing("late"); missing("early");

    // A function's first call may run without caches of its own, later ones
    // with them: the same answers in every call, whatever changed between.
    (function () {
        function Point(x) { this.x = x; this.up = null; }
        Point.prototype.twice = function () { return this.x * 2; };
        function plain(o) { o.x = o.x + 1; o.late = o.x; return o.late + o.twice() + o.none; }
        function make(x) { var q = new Point(x); return { q: q, x: q.x, none: q.none }; }
        function loop(list) { var n = 0; for (var i = 0; i < list.length; i++) n += list[i].x; return n; }
        function deep(o, n) { var x = o.x; return n ? x + deep(o.up || o, n - 1) + o.x : o.x; }
        function globals() { firstCall = firstCall + 1; return firstCall + typeof missingGlobal; }
        function text(v) { return v.length + "." + v.charAt(0); }
        function changed(o, f) { var before = o.x; f(o); return before + "," + o.x + "," + o.extra; }
        function self(o, n) { if (n) self(o, n - 1); o.x = o.x + 1; return o.x; }
        function caught(o) { try { return o.x.y.z; } catch (e) { return e instanceof TypeError; } }
        function* steps(o) { yield o.x; o.x = 7; yield o.x; yield o.none; }
        window.firstCall = 0;
        for (var turn = 1; turn < 6; turn++) {
            var o = new Point(turn), name = "call " + turn + ": ";
            o.none = 0;
            same(name + "plain", plain(o), (turn + 1) * 3); same(name + "stored", o.late, turn + 1);
            var made = make(turn);
            same(name + "make", made.q.x + made.x, turn * 2); same(name + "absent", made.none, undefined);
            same(name + "loop", loop([o, { x: 1 }, made, { y: 1, x: 2 }]), turn + 1 + 1 + turn + 2);
            var p = new Point(100); p.up = new Point(10);
            same(name + "deep", deep(p, 2), 100 + 10 + 10 + 10 + 100);
            same(name + "globals", globals(), turn + "undefined");
            same(name + "text", text("abc"), "3.a");
            same(name + "changed", changed(new Point(1), function (o) { delete o.x; Point.prototype.extra = turn; }), "1,undefined," + turn);
            delete Point.prototype.extra;
            same(name + "own calls", self(new Point(0), 3), 4);
            same(name + "caught", caught({ x: {} }), true);
            var it = steps(new Point(turn));
            same(name + "steps", [it.next().value, it.next().value, it.next().value].join(), turn + ",7,");
        }
        // More sites than a call without caches has room for.
        function large(o) {
            return (
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x + o.x +
            0);
        }
        for (turn = 1; turn < 4; turn++) { same("large " + turn, large({ x: turn }), 1100 * turn); same("large " + turn + ", another", large({ a: 1, x: turn }), 1100 * turn); }
    })();

    // Names computed at run time: literals, joined text, symbols, numbers.
    (function () {
        function at(o, k) { return o[k]; }
        var tag = Symbol("tag"), other = Symbol("tag"), proto = { up: 1, over: 2 }, turn, i;
        proto[tag] = "proto";
        var one = Object.create(proto), two = { a: 5, over: 6 }, map = {}, list = [1, 2, 3];
        one.a = 3; one.over = 4; one["1"] = "index"; one["-1"] = "minus"; one["01"] = "zero"; one["4294967295"] = "large";
        two[tag] = "own";
        Object.defineProperty(two, "live", { get: function () { return this.a + 1; }, configurable: true });
        for (i = 0; i < 200; i++) map["key-" + i] = i;
        for (turn = 0; turn < 4; turn++) {
            var n = "names " + turn + ": ";
            same(n + "own", at(one, "a") + at(two, "a"), 8);
            same(n + "joined", at(one, ["a", ""].join("")) + at(one, "o" + "ver".slice(turn & 0)), 7);
            same(n + "inherited", at(one, "up"), 1); same(n + "absent", at(one, "nowhere"), undefined);
            same(n + "symbols", [at(one, tag), at(two, tag), at(two, other)].join(), "proto,own,");
            same(n + "getter", at(two, "live"), 6);
            same(n + "numbers", [at(one, 1), at(one, "1"), at(one, -1), at(one, "-1"), at(one, "01"), at(one, 4294967295), at(one, 1.5)].join(), "index,index,minus,minus,zero,large,");
            same(n + "array", [at(list, "length"), at(list, "1"), at(list, 1.0), at("text", "length"), at("text", "1"), typeof at(list, "map"), typeof at(5, "toFixed")].join(), "3,2,2,4,e,function,function");
            same(n + "map", at(map, "key-" + (turn * 7)) + at(map, "key-199"), turn * 7 + 199); same(n + "no key", at(map, "key-200"), undefined);
        }
        proto.nowhere = "found"; same("a name that came", at(one, "nowhere"), "found");
        delete proto.nowhere; same("a name that went", at(one, "nowhere"), undefined);
        one.up = 9; same("a name in front", at(one, "up"), 9); delete one.up; same("a name behind", at(one, "up"), 1);
        proto[other] = "late"; same("a symbol that came", at(one, other), "late");
        Object.defineProperty(one, "a", { get: function () { return "got"; }, configurable: true }); same("a value became a getter", at(one, "a"), "got");
        Object.defineProperty(two, "live", { value: 1, configurable: true }); same("a getter became a value", at(two, "live"), 1);
        Object.setPrototypeOf(one, { up: "new" }); same("another prototype", at(one, "up"), "new"); same("another prototype, symbol", at(one, tag), undefined);
        map["key-200"] = 200; delete map["key-7"]; same("map changed", [at(map, "key-200"), at(map, "key-7")].join(), "200,");
        var names = Object.keys(map), sum = 0; for (i = 0; i < names.length; i++) sum += at(map, names[i]); same("map, all names", sum, 20093);
        var trap = new Proxy({}, { get: function (o, k) { return typeof k === "symbol" ? "sym" : k + "!"; } });
        same("proxy", at(trap, "a") + at(trap, tag) + at(Object.create(trap), "b"), "a!symb!");
        try { at(null, "a"); same("null", 1, 0); } catch (e) { same("null", e instanceof TypeError, true); }
        // More names than the table has places.
        var wide = []; for (i = 0; i < 100; i++) { var w = {}; for (var j = 0; j < 50; j++) w["w" + i + "_" + j] = i * j; wide.push(w); }
        for (turn = 0; turn < 2; turn++) for (i = 0, sum = 0; i < 100; i++) { for (var k in wide[i]) sum += at(wide[i], k); if (i === 99) same("many names " + turn, sum, 4950 * 1225); }
    })();

    // Matrices: each kind of typed array, offsets, ends, a buffer that goes.
    [Float32Array, Float64Array, Int8Array, Uint8Array, Uint8ClampedArray, Int16Array, Uint16Array, Int32Array, Uint32Array].forEach(function (K) {
        var buffer = new ArrayBuffer(80), t = new K(buffer, 8, 4), all = new K(buffer);
        for (var i = -1; i < 6; i++) t[i] = i + 1.5;
        var whole = K !== Float32Array && K !== Float64Array, at = 8 / K.BYTES_PER_ELEMENT;
        for (i = 0; i < 4; i++) {
            var want = !whole ? i + 1.5 : K === Uint8ClampedArray ? [2, 2, 4, 4][i] : i + 1;
            same(K.name, t[i], want); same(K.name + " by the whole", all[at + i], want);
        }
        same(K.name + " before", t[-1], undefined); same(K.name + " past the end", t[4], undefined); same(K.name + " not written", all[at + 4], 0);
        if (typeof structuredClone === "function") {
            try { structuredClone(buffer, { transfer: [buffer] }); } catch (e) { return; }
            if (buffer.byteLength === 0) { t[0] = 1; same(K.name + " transferred", t[0], undefined); }
        }
    });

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
