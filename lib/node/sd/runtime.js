// Return one dispatch function to the host. All callbacks run on the VM thread.
((print, now, argv, cwd) => {
    const timers = new Map();
    let nextId = 1;
    const empty = Object.freeze([]);
    function schedule(repeat) {
        return function (fn, delay) {
            if (typeof fn !== "function") throw new TypeError("Expected a callback");
            const n = Math.trunc(Number(delay));
            const ms = n >= 1 && n <= 2147483647 ? n : 1;
            const extra = arguments.length > 2 ? Array.prototype.slice.call(arguments, 2) : empty;
            const id = nextId++;
            timers.set(id, {fn, at: now() + ms, every: repeat ? ms : 0, extra});
            return id;
        };
    }
    globalThis.global = globalThis;
    globalThis.console = {log: print, info: print, warn: print, error: print};
    globalThis.process = {argv, cwd: () => cwd, platform: "cardputeros", arch: "arm64", exitCode: 0};
    globalThis.setTimeout = schedule(false);
    globalThis.setInterval = schedule(true);
    globalThis.clearTimeout = globalThis.clearInterval = id => { timers.delete(id); };
    globalThis.queueMicrotask = fn => {
        if (typeof fn !== "function") throw new TypeError("Expected a callback");
        Promise.resolve().then(() => fn());
    };

    // Dispatch at most one event before the next microtask checkpoint.
    return () => {
        let id, first;
        for (const [key, timer] of timers) {
            if (!first || timer.at < first.at) { id = key; first = timer; }
        }
        if (!first) return -1;
        const remaining = first.at - now();
        if (remaining > 0) return Math.ceil(remaining);
        if (first.every) first.at = now() + first.every;
        else timers.delete(id);
        first.fn(...first.extra);
        return 0;
    };
})
