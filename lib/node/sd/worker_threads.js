const api=globalThis.__czWorkers;
export const {Worker,isMainThread,parentPort,workerData,threadId,MessagePort,
    coreId,now,copy,sleepUntil}=api;
export default api;
