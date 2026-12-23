// Run unchanged on Node and in the guest. Keep old results across reuse.
import {AsyncLocalStorage} from "node:async_hooks";
function check(label,value) { if (!value) throw Error("iterator contract: "+label); }
let closed=0;
async function* range() {
    try {
        for (let i=0;i<64;i++) { await 0; yield i; }
    } finally { closed++; }
}
const seq=range(), first=await seq.next();
for (let i=1;i<64;i++) check("sequence",(await seq.next()).value===i);
check("retained result",(await seq.next()).done && !first.done && first.value===0 && closed===1);
const q=range(), a=q.next(), b=q.next(), stop=q.return(9), end=q.next();
const [x,y,z,last]=await Promise.all([a,b,stop,end]);
check("queued return",a!==b && x!==y && x.value===0 && y.value===1 && z.done && z.value===9 && last.done && closed===2);
const t=range(), reason=Error("stop");
const values=await Promise.all([t.next(),t.throw(reason).catch(e=>e),t.next()]);
check("queued throw",values[0].value===0 && values[1]===reason && values[2].done && closed===3);

// Promise resolution can run a getter after unlinking the request.
const r=range();
let nested;
try {
    Object.defineProperty(Object.prototype,"then",{configurable:true,get(){
        if (Object.hasOwn(this,"done")) {
            delete Object.prototype.then;
            nested=r.next();
        }
    }});
    check("first value",(await r.next()).value===0);
} finally { delete Object.prototype.then; }
check("reentry",(await nested).value===1);
await r.return();
check("cleanup",closed===4);

const completed=range();
const returned=completed.return(Promise.resolve(7));
const after=completed.next(), more=completed.next();
check("drain after return",(await returned).value===7 && (await after).done && (await more).done);

const ctx=new AsyncLocalStorage();
function* sync() {
    try { yield Promise.resolve(1); yield {then(ok){ok(2)}}; yield undefined; }
    finally { closed++; }
}
async function run(id) {
    const out=[];
    for await (const n of sync()) {
        check("async context",ctx.getStore()===id);
        out.push(n);
        if (id===1 && n===2) break;
    }
    check("unwrap",out[0]===1 && out[1]===2 && out.length===(id===1?2:3));
}
await Promise.all([ctx.run(1,run,1),ctx.run(2,run,2)]);
check("break cleanup",closed===6);
let i=0;
const user={ [Symbol.iterator](){ return this; },
    next(){return i++===0 ? {value:Promise.resolve(42),done:false} : {done:true};} };
for await (const v of user) check("custom iterator value",v===42);
check("custom iterator end",i===2);
// Even a primitive await must resume in a job, with its original frame.
const order=[];
const pending=ctx.run(3,async()=>{
    order.push("start");
    await 0;
    check("primitive context",ctx.getStore()===3);
    order.push("resume");
    await Promise.resolve(1);
    check("fulfilled context",ctx.getStore()===3);
    order.push("end");
});
Promise.resolve().then(()=>order.push("then"));
order.push("sync");
await pending;
check("microtask order",order.join()==="start,sync,resume,then,end");
const primitives=[undefined,null,false,0,-0,NaN,42n,"text",Symbol("x")];
async function* primitiveValues(){ for (const x of primitives) yield x; }
for (const source of [primitives,primitiveValues()]) {
    let at=0;
    for await (const x of source) check("identity",Object.is(x,primitives[at++]));
    check("all primitives",at===primitives.length);
}
// Keep queued object values alive until resume, including a truly pending yield.
let unlock;
const gate=new Promise(resolve=>{unlock=resolve});
let reads=0;
const object={get then(){reads++;}};
async function* mixed(){
    yield object;
    yield Promise.resolve(9);
    yield gate;
    yield {then(resolve){resolve(11)}};
}
const iterator=mixed();
const held=await iterator.next();
check("object resolution",held.value===object && reads===1);
check("fulfilled yield",(await iterator.next()).value===9);
const waiting=iterator.next(), queued=iterator.next();
unlock(10);
check("pending yield",(await waiting).value===10 && (await queued).value===11);
check("object retained",(await iterator.next()).done && held.value===object && reads===1);
const badPromise=Promise.resolve(7);
Object.defineProperty(badPromise,"constructor",{get(){throw reason}});
for (const value of [badPromise,{get then(){throw reason}}, {then(ok,no){no(reason)}}]) {
    const g=(async function*(){yield value})();
    check("rejected yield",await g.next().catch(e=>e)===reason);
    check("rejected end",(await g.next()).done);
}
check("non-callable handler",await Promise.resolve(42).then({})===42);
// A normal break, a labelled continue and a return must await closing.
let closes=0;
const source={
    [Symbol.asyncIterator](){return this},
    async next(){return {value:7,done:false}},
    async return(){await 0; closes++; return {done:true}}
};
for await (const v of source) break;
check("async break",closes===1);
outer: for(let n=0;n<2;n++){
    check("async continue",closes===n+1);
    for await(const v of source) continue outer;
}
async function take(){for await(const v of source)return v}
check("async return",await take()===7 && closes===4);
let invalid=false;
try {
    for await (const v of {...source,async return(){return 1}}) break;
} catch(e) {invalid=e instanceof TypeError}
check("invalid close result",invalid);
console.log("iterators-ok");
