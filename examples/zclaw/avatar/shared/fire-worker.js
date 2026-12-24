import {workerData,copy,now,sleepUntil} from "node:worker_threads";
import {cells,field} from "./fire-field.js";
const {frames,noise,epoch,tick,fps}=workerData;
const state=new Int32Array(frames,0,8);
const temp=new Uint8Array(cells),tape=new Int8Array(256);
copy(frames,32,temp.buffer,0,cells);
copy(noise,0,tape.buffer,0,256);
const sim=field(tape,temp);
let last=tick;
while(true){
    const gen=1+Math.floor((now()-epoch)*fps/1000),k=gen%3;
    const target=tick+(gen-1)*(30/fps);
    const fuel=Atomics.load(state,7);
    for(let n=Math.max(last+1,target-2);n<=target;n++)sim.step(n,fuel);
    last=target;
    if(Atomics.compareExchange(state,1+k,0,1)===0){
        copy(temp.buffer,0,frames,32+k*cells,cells);
        Atomics.store(state,4+k,gen);
        Atomics.store(state,1+k,0);
        Atomics.store(state,0,gen);
    }
    if(!sleepUntil(epoch+gen*1000/fps))break;
}
