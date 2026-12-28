import {Readable} from "node:stream";
import {createReadStream,createWriteStream,promises as fs} from "node:fs";
import {pipeline} from "node:stream/promises";
import {tmpdir} from "node:os";
import {join} from "node:path";

const device=process.platform==="cardputeros";
function check(ok,what) { if (!ok) throw Error("operators "+what); }
async function rejects(task,code) {
    try { await task(); } catch (e) { if (e.code===code) return; throw e; }
    throw Error("missing "+code);
}
const rows=()=>Readable.from([1,2,3,4,5]);
let pending=0,peak=0,release;
const gate=new Promise(resolve=>{release=resolve;});
const mapped=rows().map(async (n,{signal})=>{
    check(!signal.aborted,"signal");
    peak=Math.max(peak,++pending);
    if (n===1) await gate;
    if (n===2) release();
    pending--;
    return n*2;
},{concurrency:2,highWaterMark:0});
check((await mapped.toArray()).join()==="2,4,6,8,10" && peak===2,"ordered concurrency");
const values=await rows().filter(async x=>x%2).flatMap(x=>[x,-x]).drop(1).take(3).toArray();
check(values.join()==="-1,3,-3","chain");
check(await rows().some(n=>n===3) && await rows().every(n=>n>0),"predicates");
check(await rows().find(x=>x>2)===3 && await rows().find(()=>false)===undefined,"find");
let count=0;
await rows().forEach(async n=>{ count+=n; },{concurrency:2});
check(count===15 && await rows().reduce(async (a,x)=>a+x)===15,"reduce");
check(await Readable.from([]).reduce((a,x)=>a+x,42)===42,"initial");
await rejects(()=>Readable.from([]).reduce((a,x)=>a+x),"ERR_MISSING_ARGS");
await rejects(()=>rows().map(x=>x,{concurrency:0}),"ERR_OUT_OF_RANGE");
await rejects(()=>rows().drop(-1),"ERR_OUT_OF_RANGE");
await rejects(()=>rows().map(null),"ERR_INVALID_ARG_TYPE");
await rejects(()=>rows().toArray({signal:AbortSignal.abort()}),"ABORT_ERR");
let pulled=0,returned=false;
async function* many() {
    try { for (let i=0;i<10000;i++) { pulled++; yield i; } }
    finally { returned=true; }
}
const src=Readable.from(many());
check(await src.map(x=>x,{concurrency:2,highWaterMark:1}).find(x=>x===2)===2,"short circuit");
await new Promise(done=>setTimeout(done,5));
check(returned && pulled<16,"bounded read "+pulled);
if (device) {
    const idle=new Readable({read(){}});
    const stop=new AbortController();
    const result=idle.map(n=>n,{signal:stop.signal}).toArray();
    setTimeout(()=>stop.abort(),5);
    await rejects(()=>result,"ABORT_ERR");
    check(idle.destroyed,"abort blocked read");
}
const dir=await fs.mkdtemp(join(tmpdir(),"ops-"));
try {
    const src=join(dir,"src"),dst=join(dir,"dst");
    await fs.writeFile(src,"abcdef");
    const source=()=>createReadStream(src,{highWaterMark:1});
    await pipeline(source().map(b=>b.toString().toUpperCase()),createWriteStream(dst));
    check(await fs.readFile(dst,"utf8")==="ABCDEF","pipeline");
    if (device) {
        const fail=source().map(b=>{
            if (b[0]===99) throw Object.assign(Error("failure"),{code:"BAD_ROW"});
            return b;
        });
        await rejects(()=>pipeline(fail,createWriteStream(dst)),"BAD_ROW");
        check(await fs.readFile(dst,"utf8")==="ABCDEF","rollback");
    }
} finally { await fs.rm(dir,{recursive:true,force:true}); }
console.log("operators-ok");
