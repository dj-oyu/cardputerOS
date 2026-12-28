import timers, {promises} from "node:timers";
import sleepTimers from "timers/promises";
import {createRequire} from "node:module";
import assert from "node:assert/strict";
const req = createRequire("/sd/scripts/timers.mjs");
assert.equal(req("timers").promises,promises);
assert.equal(promises,sleepTimers);
assert.equal(timers.setTimeout,setTimeout);
assert.throws(()=>setTimeout(null,1),{code:"ERR_INVALID_ARG_TYPE"});
const forbidden = ()=>{throw Error("cancelled callback fired")};
const cancelled = setTimeout(forbidden,1);
clearTimeout(String(cancelled));
cancelled.refresh();
clearInterval(+setTimeout(forbidden,1));
setInterval(forbidden,1)[Symbol.dispose]();
setImmediate(forbidden)[Symbol.dispose]();
setTimeout(forbidden,1).close().refresh();
const seen=[];
await new Promise(resolve=>{
    const immediate=setImmediate(function(a,b){
        assert.equal(this,immediate);
        seen.push(a+b);
        resolve();
    },20,22);
    assert(immediate.hasRef());
    assert.equal(immediate.unref(),immediate);
    assert(!immediate.hasRef());
    immediate.ref().ref();
});
assert.deepEqual(seen,[42]);
let runs=0;
await new Promise(resolve=>{
    const handle=setTimeout(function(value) {
        assert.equal(this,handle);
        assert.equal(value,"tick");
        if (++runs===1) this.refresh();
        else resolve();
    },5,"tick");
    assert(handle.hasRef());
    assert.equal(handle.unref().unref(),handle);
    assert(!handle.hasRef());
    assert.equal(handle.ref().refresh(),handle);
});
assert.equal(runs,2);
let fired=0;
const again=setTimeout(()=>fired++,5);
await promises.setTimeout(25);
assert.equal(fired,1);
again.refresh();
await promises.setTimeout(25);
assert.equal(fired,2);
const sequence=[];
await new Promise(resolve=>{
    const a=setTimeout(()=>{sequence.push("a");resolve();},60);
    setTimeout(()=>sequence.push("b"),70);
    setTimeout(()=>a.refresh(),30);
});
assert.deepEqual(sequence,["b","a"]);
let ticks=0;
await new Promise(resolve=>{
    const interval=setInterval(function(){
        assert.equal(this,interval);
        if (++ticks===3) {clearTimeout(+this);resolve();}
    },4);
});
const batch=[];
for (let i=0;i<512;i++) batch.push(setTimeout(forbidden,60000-i));
for (let i=0;i<512;i+=3) batch[i].refresh();
for (let i=0;i<512;i++) clearTimeout(batch[(i*73)%512]);
await promises.setTimeout(10);
assert.equal(ticks,3);
setTimeout(forbidden,60000).unref();
setInterval(forbidden,60000).unref();
setImmediate(forbidden).unref();
console.log("timer-handles-ok");
