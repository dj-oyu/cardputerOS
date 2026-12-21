(() => {
    const now = () => process.uptime() * 1000;
    const performance = {now, timeOrigin: Date.now() - now()};
    function Event(type, init) {
        this.type = String(type);
        this.bubbles = !!(init && init.bubbles);
        this.cancelable = !!(init && init.cancelable);
        this.composed = !!(init && init.composed);
        this.defaultPrevented = false;
        this.target = null;
        this.currentTarget = null;
        this.eventPhase = 0;
        this.timeStamp = performance.now();
        this._stopProp = false;
        this._stopImmediate = false;
    }
    Event.prototype.preventDefault = function () { if (this.cancelable) this.defaultPrevented = true; };
    Event.prototype.stopPropagation = function () { this._stopProp = true; };
    Event.prototype.stopImmediatePropagation = function () { this._stopProp = true; this._stopImmediate = true; };
    Event.prototype.composedPath = function () { return [this.target || this]; };

    function CustomEvent(type, init) {
        Event.call(this, type, init);
        this.detail = init !== undefined && init !== null && "detail" in init ? init.detail : null;
    }
    CustomEvent.prototype = Object.create(Event.prototype);
    CustomEvent.prototype.constructor = CustomEvent;

    // ---- EventTarget ----------------------------------------------------------------------
    // ONE null-prototype map per target: type -> live array of [listener, once] pairs.
    function EventTarget() { this._et = Object.create(null); }

    function onceFlag(options) { return !!(options && options.once); }
    const resistStop = Symbol.for("nodejs.resistStopPropagation");

    EventTarget.prototype.addEventListener = function (type, listener, options) {
        if (listener === undefined || listener === null) return;
        if (typeof listener !== "function" && typeof listener.handleEvent !== "function") return;
        const k = String(type);
        const map = this._et || (this._et = Object.create(null));
        const list = map[k];
        const protectedListener = !!options?.[resistStop];
        if (!list) { map[k] = [[listener, onceFlag(options), protectedListener]]; return; }
        for (let i = 0; i < list.length; i++) {
            if (list[i][0] === listener) {
                return;
            }
        }
        list.push([listener, onceFlag(options), protectedListener]);
    };

    EventTarget.prototype.removeEventListener = function (type, listener) {
        const map = this._et;
        if (!map || listener === undefined || listener === null) return;
        const list = map[String(type)];
        if (!list) return;
        for (let i = 0; i < list.length; i++) {
            if (list[i][0] === listener) {
                list[i][0] = null; // Invalidate entries in active dispatch snapshots.
                list.splice(i, 1);
                break;
            }
        }
    };

    // Protected fire core shared by dispatchEvent AND the WebSocket engine pump: snapshot the
    // live list, honour `once` (removed BEFORE the callback, §2.6 step 12), stop on
    // stopImmediatePropagation(). `swallowErrors` mirrors the Web rule that listener exceptions
    // never reach the dispatcher (the WS pump keeps its historical propagating shape).
    EventTarget.prototype.__czFire = function (type, event, swallowErrors) {
        const map = this._et || (this._et = Object.create(null));
        const list = map[String(type)];
        if (!list || list.length === 0) return;
        const snapshot = list.slice();
        for (let i = 0; i < snapshot.length; i++) {
            const entry = snapshot[i];
            if (event._stopImmediate && !entry[2]) continue;
            const fn = entry[0];
            if (!fn) continue;
            if (entry[1]) {
                entry[0] = null;
                const live = map[String(type)];
                const idx = live.indexOf(entry);
                if (idx >= 0) live.splice(idx, 1);
            }
            const call = typeof fn === "function" ? fn : fn.handleEvent;
            // Object listeners get `this === listener`; plain function
            // listeners keep the traditional event-target receiver.
            const receiver = typeof fn === "function" ? this : fn;
            if (swallowErrors) { try { call.call(receiver, event); } catch (_e) {} }
            else { call.call(receiver, event); }
        }
    };

    EventTarget.prototype.dispatchEvent = function (event) {
        if (!event || typeof event.type !== "string") throw new TypeError("dispatchEvent requires an event with a string type");
        event.target = this;
        event.currentTarget = this;
        if (!(event instanceof Event)) {
            event._stopImmediate = false;
            if (event.defaultPrevented === undefined) event.defaultPrevented = false;
            if (typeof event.preventDefault !== "function") {
                event.preventDefault = function () { if (this.cancelable !== false) this.defaultPrevented = true; };
            }
        }
        this.__czFire(event.type, event, true);
        event.currentTarget = null;
        event._stopImmediate = event._stopProp = false;
        return !event.defaultPrevented;
    };

    function dataCloneError(msg) {
        return new DOMException(msg, "DataCloneError");
    }

    function cloneValue(v, seen) {
        if (typeof v === "function" || typeof v === "symbol") {
            throw dataCloneError("could not clone " + typeof v + " values");
        }
        if (v === null || typeof v !== "object") return v; // primitives (incl. bigint) are shared
        if (seen.has(v)) return seen.get(v);               // circular reference -> existing copy
        if (v instanceof DOMException) {
            const copy = new DOMException(v.message,v.name);
            seen.set(v,copy);
            return copy;
        }
        if (v instanceof Blob) {
            const copy = v instanceof File ? new File([v],v.name,{type:v.type,lastModified:v.lastModified})
                : v.slice(0,v.size,v.type);
            seen.set(v,copy);
            return copy;
        }

        if (v instanceof Date) { const d = new Date(v.getTime()); seen.set(v, d); return d; }
        if (v instanceof RegExp) {
            const r = new RegExp(v.source, v.flags);
            seen.set(v, r);
            return r;
        }
        if (v instanceof Map) {
            const m = new Map();
            seen.set(v, m);
            const entries = [];
            v.forEach(function (val, key) { entries.push([key, val]); }); // snapshot: iteration while cloning must not alias
            for (let i = 0; i < entries.length; i++) m.set(cloneValue(entries[i][0], seen), cloneValue(entries[i][1], seen));
            return m;
        }
        if (v instanceof Set) {
            const s = new Set();
            seen.set(v, s);
            const vals = [];
            v.forEach(function (val) { vals.push(val); });
            for (let i = 0; i < vals.length; i++) s.add(cloneValue(vals[i], seen));
            return s;
        }
        if (v instanceof ArrayBuffer) { const ab = v.slice(0); seen.set(v, ab); return ab; } // backing BYTES copied
        if (ArrayBuffer.isView(v)) {
            const buffer = cloneValue(v.buffer, seen);
            const copy = v instanceof DataView
                ? new DataView(buffer, v.byteOffset, v.byteLength)
                : new (globalThis[Object.getOwnPropertyDescriptor(
                    Object.getPrototypeOf(Uint8Array.prototype), Symbol.toStringTag).get.call(v)])
                    (buffer, v.byteOffset, v.length);
            seen.set(v, copy);
            return copy;
        }
        if (v instanceof WeakMap || v instanceof WeakSet || v instanceof Promise)
            throw dataCloneError("Unsupported object");
        const out = Array.isArray(v) ? new Array(v.length) :
            v instanceof Error ? new Error(v.message) : {};
        seen.set(v, out);
        if (v instanceof Error) {
            out.name = v.name;
            if ("cause" in v) out.cause = cloneValue(v.cause, seen);
        }
        for (const key of Object.keys(v))
            Object.defineProperty(out, key, {value:cloneValue(v[key], seen),
                writable:true, enumerable:true, configurable:true});
        return out;
    }
    globalThis.structuredClone = function structuredClone(value, options) {
        if (!arguments.length) throw new TypeError("Missing value");
        if (options?.transfer != null) throw dataCloneError("Transfer lists are unsupported");
        return cloneValue(value, new Map());
    };

    EventTarget.call(performance);
    Object.setPrototypeOf(performance, EventTarget.prototype);
    const load = globalThis.__perfHooks;
    delete globalThis.__perfHooks;
    for (const key of ["mark","measure","clearMarks","clearMeasures","getEntries","getEntriesByType",
                       "getEntriesByName","timerify","toJSON"])
        Object.defineProperty(performance, key, {configurable:true, get() { return load().performance[key]; }});
    for (const key of ["Performance","PerformanceMark","PerformanceMeasure","PerformanceEntry",
                       "PerformanceObserver","PerformanceObserverEntryList"])
        Object.defineProperty(globalThis, key, {configurable:true, get() { return load()[key]; }});
    Object.assign(globalThis, {Event, CustomEvent, EventTarget, performance});
})();
