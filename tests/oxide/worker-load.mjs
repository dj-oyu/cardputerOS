// Use a disposable test SD. The mutation exercise replaces worker-dep.ts.
import {Worker} from "node:worker_threads";
import {readFileSync,writeFileSync} from "node:fs";
const path="./worker-entry.tsx",dep="/sd/worker-dep.ts";
const mutate=process.argv[2]==="mutate";
let saved;
const spawn=defer=>new Worker(path,{workerData:{n:41,defer}});
function verify(worker,answer){
    return new Promise((resolve,reject)=>{
        let value;
        worker.on("message",m=>{value=typeof m==="number"?m:m.props.children});
        worker.on("error",reject);
        worker.on("exit",rc=>{
            if(rc||value!==answer)reject(Error("unexpected answer "+value+" rc="+rc));
            else resolve();
        });
    });
}
try{
    for(const workerData of [true,false]){
        await verify(new Worker("./worker-lazy.mjs",{workerData}),42);
    }
    await verify(new Worker("./worker-number.ts",{workerData:41}),42);
    let failed=false;
    try{await verify(new Worker("./worker-number.ts",{workerData:-1}),0)}
    catch(e){failed=e.message.includes("negative worker input")}
    if(!failed)throw Error("Worker entry rejection lost");
    const a=spawn(true),done=verify(a,42);
    await verify(spawn(false),42);
    if(mutate){
        saved=readFileSync(dep,"utf8");
        const changed=saved.replace("value + 1","value + 2");
        if(saved===changed)throw Error("Missing fixture");
        writeFileSync(dep,changed);
        await verify(spawn(false),43);
    }
    a.postMessage("resume");
    await done;
    console.log("WORKER_LOAD_OK",mutate?"mutation":"pair");
}finally{
    if(saved)writeFileSync(dep,saved);
}
