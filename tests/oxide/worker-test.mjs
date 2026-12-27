import {Worker,isMainThread} from 'node:worker_threads';
if(!isMainThread)throw Error("Not parent");
const buffer=new SharedArrayBuffer(16), array=new Int32Array(buffer);
const source=`
const {workerData,parentPort,isMainThread,threadId,coreId}=require("node:worker_threads");
const words=new Int32Array(workerData.buffer);
if(isMainThread || !coreId || words.length!==4)throw Error("Worker identity");
for(let i=0;i<500;i++)Atomics.add(words,0,1);
parentPort.postMessage({ready:threadId,core:coreId});
parentPort.once("message",value=>{
    if(value!=="go")throw Error("Bad port");
    if(workerData.wait){
        Atomics.store(words,2,1);
        const result=Atomics.wait(words,1,0,1500);
        parentPort.postMessage("wait:"+result);
    }else parentPort.postMessage("sent");
});`;
let ready=0,ended=0,ok=false;
const list=[];
for(let i=0;i<2;i++){
    const worker=new Worker(source,{eval:true,workerData:{buffer,wait:!i}});
    list.push(worker);
    worker.on("message",m=>{
        console.log("message",JSON.stringify(m));
        if(m==="wait:ok")ok=true;
        if(m.ready && ++ready===2){
            if(Atomics.load(array,0)!==1000)throw Error("lost update");
            for(const item of list)item.postMessage("go");
            const tick=setInterval(()=>{
                if(Atomics.notify(array,1,1)===1)clearInterval(tick);
            },10);
        }
    });
    worker.on("exit",code=>{
        if(code)throw Error("exit "+code);
        if(++ended===2 && ok){
            const bad=new Worker('throw Error("expected-error")',{eval:true});
            let caught=false;
            bad.on("error",e=>{caught=e.message.includes("expected-error")});
            bad.on("exit",code=>{
                if(!code||!caught)throw Error("exception propagation");
                const loop=new Worker('require("worker_threads").parentPort.postMessage(1);while(true){}',{eval:true});
                loop.on("message",()=>loop.terminate().then(rc=>{
                    if(!rc)throw Error("did not terminate");
                    const file=new Worker("/sd/worker-file.js",{workerData:{n:41}});
                    let result;
                    file.on("message",m=>{result=m});
                    file.on("exit",code=>{
                        if(code||result!==42)throw Error("file worker");
                        console.log("WORKERS_OK");
                    });
                }));
            });
        }
    });
}
