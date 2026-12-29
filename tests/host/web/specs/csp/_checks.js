// What a page may do under its policy.  next: the address of the page after this one.
async function checks(may, next) {
    await kit.group(async function code() {
        const made = {
            "eval": () => (0, eval)("6 * 7"),
            "new Function": () => new Function("a", "return a * 7")(6),
            "Function by its instance": () => (() => {}).constructor("return 42")(),
            "a generator": () => Object.getPrototypeOf(function* () {}).constructor("yield 42")().next().value,
        };
        for (const [name, fn] of Object.entries(made))
            if (may) kit.is(name, fn(), 42); else kit.throws(name, fn, "EvalError");
        const Async = (async () => {}).constructor;
        if (may) kit.is("async", await Async("return 42")(), 42); else kit.throws("async", () => Async("return 42"), "EvalError");
        kit.is("what is no text", [(0, eval)(42), (0, eval)()], [42, undefined]);
        try { (0, eval)("1"); } catch (e) { kit.is("its class", [e instanceof EvalError, e instanceof Error], [true, true]); }
        globalThis.ticks = 0;
        setTimeout("ticks++");
        setTimeout(() => { ticks += 10; }, 1);
        const every = setInterval("ticks += 100", 5);
        await kit.sleep(150);
        clearInterval(every);
        kit.is("timers", [ticks % 100, ticks >= 100], may ? [11, true] : [10, false]);
        document.getElementById("p").click();
        kit.is("onclick is another matter", globalThis.pressed, "object");
        const s = document.createElement("script");
        s.textContent = "globalThis.added = 1";
        document.head.append(s);
        await kit.sleep(50);
        kit.is("a script that a script adds", globalThis.added, 1);
        // parts of the Web app that are compiled at their first use
        kit.is("ranges", document.createRange().collapsed, true);
        kit.is("numbers", new Intl.NumberFormat("en").format(1234), "1,234");
        kit.is("streams", typeof new ReadableStream().getReader, "function");
        if (!may) kit.throws("and still not", () => (0, eval)("1"), "EvalError");
    });
    if (next) { kit.page(); location.href = next; } else kit.done();
}
