// The same as stack.mjs in a Worker, whose VM has a stack of its own (OW_STACK in lib/oxide/workers.h).
import {Worker} from "node:worker_threads";
const source = `
const {parentPort} = require("node:worker_threads");
const shapes = [function f() { [1].map(f); }, function f() { [2, 1].sort(f); }, function f() { Reflect.apply(f, null, []); }];
parentPort.postMessage(shapes.map(f => { try { f(); return "no exception"; } catch (e) { return e.name; } }).join());`;
const worker = new Worker(source, {eval: true});
worker.on("message", m => console.log(m === "InternalError,InternalError,InternalError" ? "stack-worker-ok" : "stack-worker-failed " + m));
