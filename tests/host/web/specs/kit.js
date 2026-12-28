// The checks of a spec page (docs/modules/web.md, "Specs").  The same page runs in the Web app under QEMU and in a
// desktop browser, so what it expects is what browsers do.  Everything goes out through console.log in "KIT" lines:
//   KIT BAD <name>: <got>, not <want>     KIT page <good> <bad>     KIT done     KIT act <n> <what the user does>
// The Web app logs 60 lines a page: good checks are only counted.
(() => {
    "use strict";
    let good = 0, bad = 0, acts = 0;
    const text = v => { try { return JSON.stringify(v, (k, x) => x === undefined ? "undefined" : typeof x === "number" && !isFinite(x) ? String(x) : x) ?? String(v); } catch { return String(v); } };
    const say = s => console.log("KIT " + s);
    const count = (ok, line) => { if (ok) good++; else { bad++; say("BAD " + line.slice(0, 150)); } return ok; };
    const sleep = ms => new Promise(r => setTimeout(r, ms));
    globalThis.kit = {
        is(name, got, want) { return count(text(got) === text(want), `${name}: ${text(got).slice(0, 60)}, not ${text(want).slice(0, 60)}`); },
        near(name, got, want, by = 1) { return count(Math.abs(got - want) <= by, `${name}: ${got}, not ${want}`); },
        ok(name, got) { return count(!!got, `${name}: ${text(got)}`); },
        throws(name, fn, error) {
            try { fn(); } catch (e) { return count(e.name === error, `${name}: throws ${e.name}, not ${error}`); }
            return count(false, `${name}: does not throw`);
        },
        async rejects(name, promise, error) {
            try { await promise; } catch (e) { return count(e.name === error, `${name}: rejects ${e.name}, not ${error}`); }
            return count(false, `${name}: does not reject`);
        },
        sleep,
        /** Waits until fn() is true. */
        async until(name, fn, ms = 4000) {
            for (const end = Date.now() + ms; Date.now() < end; await sleep(30)) if (fn()) return count(true);
            return count(false, `${name}: did not happen`);
        },
        /** What only a user can do; then waits for `fn`.  what: "type TEXT", "key NAME" (Enter Tab Escape Backspace Delete
         * ArrowLeft ArrowRight ArrowUp ArrowDown Home End Space, one letter; "Shift+Tab"). */
        act(what, fn = () => true) { say(`act ${++acts} ${what}`); return this.until(what, fn); },
        /** A press in the middle of an element. */
        click(e, fn) {
            const r = e.getBoundingClientRect();
            return this.act(`click ${Math.round(r.x + r.width / 2)} ${Math.round(r.y + r.height / 2)}`, fn);
        },
        /** After the checks of a page.  `next`: a page follows, by whatever way the spec is about. */
        page() { say(`page ${good} ${bad}`); good = bad = 0; },
        done() { this.page(); say("done"); },
        /** Runs the checks of the page, one group after the other; an error in one is a bad check. */
        async run(...groups) { await this.group(...groups); this.done(); },
        async group(...groups) {
            for (const g of groups) try { await g(); } catch (e) { count(false, `${g.name}: ${e?.name} ${e?.message}`); }
        },
    };
    addEventListener("error", e => count(false, `error: ${e.message}`));
    addEventListener("unhandledrejection", e => count(false, `rejection: ${e.reason?.message ?? e.reason}`));
})();
