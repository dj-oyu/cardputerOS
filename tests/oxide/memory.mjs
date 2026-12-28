const before = process.memoryUsage();
const data = Buffer.alloc(65536);
const view = data.subarray(3);
const after = process.memoryUsage();
console.log("memory-stats",JSON.stringify([before,after]));
if (view.length !== 65533 || after.arrayBuffers !== before.arrayBuffers + data.length ||
    after.external !== after.arrayBuffers || after.heapUsed <= 0 ||
    after.heapTotal + after.external !== after.rss || after.peakRss < after.rss ||
    after.memoryLimit !== 8388608 || process.memoryUsage.rss() <= 0)
    throw Error("memory accounting " + JSON.stringify([before,after]));
console.log("memory-limit-check");
let refused = false;
try { new ArrayBuffer(after.memoryLimit + 1); } catch { refused = true; }
if (!refused || data.length !== 65536) throw Error("heap cap");
console.log("memory-ok");
