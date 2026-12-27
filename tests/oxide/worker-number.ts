import {parentPort,workerData} from "node:worker_threads";
import {plus} from "./worker-dep";
const n:number=workerData;
if(n<0)throw Error("negative worker input");
parentPort!.postMessage(plus(n));
