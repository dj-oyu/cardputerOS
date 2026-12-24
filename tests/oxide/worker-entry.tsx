import {parentPort,workerData,isMainThread} from "node:worker_threads";
import {plus} from "./worker-dep";

function Answer({n}:{n:number}) { return <Text>{plus(n)}</Text> }
if (isMainThread) throw Error("wrong VM");
if (!Number.isFinite(performance.now())) throw Error("clock");
const send=()=>parentPort!.postMessage(<Answer n={workerData.n}/>);
if(workerData.defer)parentPort!.once("message",send);
else send();
