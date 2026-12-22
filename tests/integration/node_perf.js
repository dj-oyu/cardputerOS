function check(ok, label) { if (!ok) throw Error(label); }
const p = performance;
p.mark("begin", {startTime:2});
const {performance: perf, PerformanceMark: Mark, PerformanceObserver: Observer, timerify} =
    await import("node:perf_hooks");
check(p === perf && p instanceof Performance && Observer === PerformanceObserver &&
      p.getEntries()[0] instanceof Mark && p.timeOrigin > 0, "global performance");
const bytes = new Uint8Array([1,2,3]);
const data = {bytes, view:bytes.subarray(1), values:new Map()};
data.self = data;
data.values.set(data, bytes);
const m = p.mark("begin", {startTime:7, detail:data});
bytes[1] = 4;
check(m.detail.self === m.detail && m.detail.view[0] === 2 &&
      m.detail.view.buffer === m.detail.bytes.buffer && m.detail.values.get(m.detail) === m.detail.bytes,
      "detail snapshot");
const early = p.measure("early", {end:"begin", duration:5});
const span = p.measure("span", {start:"begin", duration:10, detail:{n:3}});
check(early.startTime === 2 && span.startTime === 7 && span.duration === 10 &&
      span.toJSON().detail.n === 3 && span instanceof PerformanceMeasure, "measure");
check(p.getEntriesByName("begin","mark").length === 2 && p.getEntriesByType("measure")[0] === early,
      "timeline");
function fails(fn, expected) {
    try { fn(); } catch (e) { if (e.name === expected || e.code === expected) return; throw e; }
    throw Error("expected " + expected);
}
fails(()=>p.measure("bad",{start:1,end:2,duration:1}),"ERR_PERFORMANCE_MEASURE_INVALID_OPTIONS");
fails(()=>p.mark("bad",{detail:()=>0}),"DataCloneError");
const batches = [];
const observer = new Observer((list,self)=>{
    check(self === observer && list instanceof PerformanceObserverEntryList,"callback");
    batches.push(list);
});
observer.observe({type:"measure",buffered:true});
observer.observe({type:"mark"});
p.mark("end",{startTime:15});
p.measure("range","begin","end");
check(!batches.length,"async");
await new Promise(resolve=>setImmediate(resolve));
check(batches.length === 1 && batches[0].getEntries().length === 4 &&
      batches[0].getEntriesByName("range")[0].duration === 8 &&
      batches[0].getEntriesByType("measure").length === 3,"buffered");
observer.disconnect();
observer.observe({entryTypes:["mark","function"]});
p.mark("record");
check(observer.takeRecords()[0].name === "record" && !observer.takeRecords().length,"records");
const wrapped = timerify(async function work(x) { await Promise.resolve(); return this.base+x; });
check(await wrapped.call({base:3},4) === 7,"promise");
const entry = observer.takeRecords()[0];
check(entry.name === "work" && entry.entryType === "function" && entry[0] === 4 && entry.duration >= 0,"function");
observer.disconnect();
p.clearMarks("begin");
fails(()=>p.measure("missing","begin"),"SyntaxError");
p.clearMeasures();
p.clearMarks();
await new Promise(resolve=>setImmediate(resolve));
check(batches.length === 1 && !p.getEntries().length,"cleanup");
console.log("perf-ok");
