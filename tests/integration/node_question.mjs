import {createInterface} from "node:readline/promises";
import {stdin,stdout} from "node:process";
const rl=createInterface({input:stdin,output:stdout});
setTimeout(()=>console.log("input-timer"),20);
const first=await rl.question("input-first?");
const second=await rl.question("input-second?");
rl.close();
if (!stdin.isPaused() || stdin.listenerCount("data")) throw Error("stdin still active");
console.log("input-done",first,second);
