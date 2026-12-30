// Files and answers on their way: load.c has several under way at once, and says with an event (180) that one is there.
// Meanwhile the scripts go on.  page.js calls told() for the event; state.js has fetch() on top of data().
(tools => {
"use strict";
const {host, native, later} = tools;
const [ASK, TAKE, DROP, WANT, IMPORTS] = [180, 181, 182, 183, 184], BODY = 141;     // load.h, web.h
const FIND = 205;                          // lib/oxide/page.rs
const MODULES = 1000;
const waiting = new Map();                 // number -> what to call when it is there
const places = [];                         // requests that wait until another one ends

function told(n, ok) {
    const all = waiting.get(n);
    waiting.delete(n);
    for (const f of all ?? []) f(ok);
    for (const f of places.splice(0)) f();
}

/** Loads a file early; kind 0: a script, 1: a module, 2: JSON, 3: a picture, 4: a sheet.  own: it will be asked for once
    more than was announced.  Answers its number if fn(ok) will be called, 0 if it cannot be loaded early, or minus its
    number if it is there. */
function want(kind, url, own, fn) {
    const n = host(WANT, kind, own ? 0 : 1, 1, url);
    if (n > 0) waiting.set(n, [...waiting.get(n) ?? [], fn]);
    return n;
}
const drop = n => { if (n) host(DROP, Math.abs(n)); };

/** Loads a module and all that it imports as far as that is written in it, then calls done().  Nothing runs, and what
    goes wrong here goes wrong again, and is told, when the engine asks for it.  text: of an inline module at `at`. */
function graph(url, text, at, done) {
    const seen = new Set();
    let open = 1;
    const end = () => { if (!--open) done(); };
    const read = answer => {
        const [from, ...lines] = (answer ?? "").split("\n");
        for (const l of lines) if (l) {
            const to = host(FIND, +l[0], 0, 0, l.slice(1), from || at);
            if (to) load(to, +l[0]);
        }
    };
    const load = (to, json) => {
        if (seen.has(to) || seen.size >= MODULES) return;
        seen.add(to);
        open++;
        const n = want(json ? 2 : 1, to, false, ok => { if (ok && !json) read(host(IMPORTS, n)); end(); });
        if (n > 0) return;
        if (n < 0 && !json) read(host(IMPORTS, -n));
        end();
    };
    if (text !== null) read(host(IMPORTS, 0, 0, 0, text));
    else if (host(FIND, 0, 1, 0, url)) load(url, 0);
    end();
}

/** One request: [the head of the answer or "!" and what went wrong, its bytes]. */
async function data(flags, cache, url, head, body, signal) {
    let n;
    for (;;) {
        if (body && native(6, body, BODY, 0, 0, 0) !== 0) return ["!no memory for the body"];
        n = host(ASK, flags, cache, 0, url, head);
        if (n > 0) break;
        if (!n) return ["!it cannot be sent"];
        // Too many at once, or the display is off: timers wait for that.
        await new Promise(go => { if (n === -1) places.push(go); else later(go, 100); });
        signal.throwIfAborted();
    }
    return new Promise((done, stop) => {
        const abort = () => { waiting.delete(n); drop(n); stop(signal.reason); for (const f of places.splice(0)) f(); };
        waiting.set(n, [() => {
            signal.removeEventListener("abort", abort);
            done([host(TAKE, n), new Uint8Array(native(5))]);
        }]);
        signal.addEventListener("abort", abort, {once: true});
    });
}
return {told, want, drop, graph, data};
})
