import {parentPort,workerData} from "node:worker_threads";

const canvas=globalThis.OffscreenCanvas;
function check(ui,events){
    for(const [name,ready] of [["UI",ui],["Text",ui],["EventTarget",events],["structuredClone",events]]){
        const desc=Object.getOwnPropertyDescriptor(globalThis,name);
        if(!desc||("value" in desc)!==ready)throw Error("Unexpected load of "+name);
    }
    if(globalThis.OffscreenCanvas!==canvas)throw Error("Canvas replaced");
}
function ui(){
    const el=globalThis["Text"]({children:42});
    if(el.props.children!==42||el.kind!==2)throw Error("Worker JSX");
}
function events(){
    const t=new EventTarget();
    let count=0;
    t.addEventListener("ready",()=>count++);
    t.dispatchEvent(new Event("ready"));
    if(count!==1||!Number.isFinite(globalThis.performance.now()))throw Error("Worker events");
}
check(false,false);
if(workerData)ui();else events();
check(workerData,!workerData);
const first=workerData?globalThis.UI:globalThis.Event;
if(workerData)events();else ui();
check(true,true);
if(!Object.getOwnPropertyDescriptor(globalThis,"Svg").get)throw Error("Eager SVG");
if(typeof globalThis.Svg!=="function")throw Error("Missing SVG");
check(true,true);
if(first!==(workerData?globalThis.UI:globalThis.Event))throw Error("Repeated init");
parentPort.postMessage(42);
