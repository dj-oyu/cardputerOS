const {parentPort,workerData}=require("node:worker_threads");
setTimeout(()=>parentPort.postMessage(workerData.n+1),20);
