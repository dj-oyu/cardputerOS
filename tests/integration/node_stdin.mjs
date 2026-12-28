import {createInterface} from "node:readline";
const lines=createInterface({input:process.stdin});
console.log("read-until",process.argv[2]);
for await (const line of lines) console.log("line-value",line);
if (!process.stdin.isPaused() || !process.stdin.readableEnded) throw Error("EOF");
console.log("stdin-ended");
