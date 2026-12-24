import { setTimeout as delay, scheduler } from "node:timers/promises";
import { promises, setImmediate as immediate } from "node:timers";

import { EventEmitter, once } from "node:events";
import path from "node:path";
import posix from "path/posix";
import os from "os";

if (path !== posix || posix.join("/sd", "a", "..", "b") !== "/sd/b") throw Error("path");
if (os.arch() !== "arm64" || !(os.freemem() > 0 && os.totalmem() >= os.freemem())) throw Error("os");
const order: string[] = [];
const cancelled = setTimeout(() => { throw Error("cancelled"); }, 1);
clearTimeout(+cancelled);
const idle = setTimeout(() => { throw Error("unref"); }, 60000).unref();
if (idle.hasRef() || !idle.ref().hasRef()) throw Error("ref");
idle.unref();
process.nextTick(() => order.push("tick"));
Promise.resolve().then(() => order.push("promise"));
queueMicrotask(() => order.push("micro"));
immediate(() => {
    order.push("immediate");
    Promise.resolve().then(() => order.push("inside"));
    process.nextTick(() => order.push("next"));
});
immediate(async () => {
    if (order.join() !== "tick,promise,micro,immediate,next,inside") throw Error(order.join());
    if (promises.setTimeout !== delay) throw Error("module identity");
    const start = process.uptime();
    const result = await delay(30, 42);
    if (process.uptime() - start < 0.029) throw Error("early wake");
    await scheduler.yield();
    const emitter = new EventEmitter();
    const received = once(emitter, "ready");
    immediate(() => emitter.emit("ready", result));
    if ((await received)[0] !== 42 || emitter.listenerCount("ready")) throw Error("events");
    const controller = new AbortController();
    const wait = delay(60000, 1, {signal: controller.signal});
    controller.abort("stop");
    try { await wait; throw Error("not cancelled"); }
    catch (err: any) { if (err.code !== "ABORT_ERR" || err.cause !== "stop") throw err; }
    const deadline = AbortSignal.timeout(10);
    try { await delay(60000, 1, {signal: deadline}); throw Error("deadline"); }
    catch (err: any) { if (err.cause?.name !== "TimeoutError") throw err; }
    let count = 0;
    const timer = setInterval(() => {
        if (++count === 3) {
            clearInterval(timer);
            console.log("events-ok", result, count);
        }
    }, 5);
    timer.refresh();
});
