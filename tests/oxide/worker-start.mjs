// Run on a disposable SD, once with .oxc and once with .oxc + .oxb.
// The literal case intentionally exercises the old explicit eval interface.
import {Worker} from "node:worker_threads";
import {readFileSync} from "node:fs";
const {copy,now}=globalThis.__czWorkers;
const path="/sd/zclaw/shared/rig-worker.js";
function asset(name){
    const b=readFileSync("/sd/layers/"+name+".spr"),out=new SharedArrayBuffer(b.byteLength);
    copy(b.buffer,b.byteOffset,out,0,b.byteLength);
    return out;
}
const assets=[{tentacle:asset("tentacle"),dome:asset("dome")},{flame:asset("flame")}];
const tape=new SharedArrayBuffer(1024),noise=new Float32Array(tape);
for(let i=0;i<256;i++)noise[i]=((i*73+19)%255)/127-1;
const frames=[new SharedArrayBuffer(83040),new SharedArrayBuffer(83040)];
async function measure(jelly,literal){
    const control=new SharedArrayBuffer(32),status=new Int32Array(control);
    const epoch=now();
    const entry=literal?readFileSync(path,"utf8"):path;
    const pair=frames.map((buffer,band)=>new Worker(entry,{eval:literal,workerData:{
        jelly,band,epoch,start:1.375,fps:30,control,frames:buffer,tape,texture:assets[jelly?0:1]
    }}));
    const spawned=now();
    let first=0,previous=0,seen=0,missed=0;
    try{
        await new Promise((resolve,reject)=>{
            const id=setInterval(()=>{
                const gen=Math.min(Atomics.load(status,0),Atomics.load(status,1));
                if(now()-epoch>12000){clearInterval(id);reject(Error("Worker timeout"));return}
                if(gen<=previous)return;
                if(!first)first=now();
                else missed+=gen-previous-1;
                previous=gen;
                if(++seen===46){clearInterval(id);resolve()}
            },2);
        });
        const end=now();
        console.log("START_BENCH",jelly?"avatar_jelly":"avatar_bon",literal?"literal":"file",
            Math.round((spawned-epoch)*1000),Math.round((first-epoch)*1000),
            Math.round((end-first)*1000),missed);
    }finally{
        await Promise.all(pair.map(w=>w.terminate()));
    }
}
for(const literal of [true,false,false,true]){
    await measure(true,literal);
    await measure(false,literal);
}
console.log("WORKER_START_OK");
