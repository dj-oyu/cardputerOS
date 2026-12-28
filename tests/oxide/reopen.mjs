import {existsSync,readFileSync,writeFileSync} from "node:fs";
const entry="/sd/typed.ts",path=entry+".czc";
if(existsSync("/sd/probe.bin")||existsSync("/sd/typed.js"))throw Error("unexpected compiler or JS");
const src=readFileSync(entry,"utf8"),p=src.indexOf("m.mix(")+2;
const t=performance.now();
toggle(entry,15);
console.log("cold cache ms",performance.now()-t);
if(oxideRoute("/verify",0)!==1||oxideRoute("/method",42)!==1664)throw Error("route");
toggle();
console.log("after reboot",JSON.stringify(indexQuery(src,p,false)));
if(!indexQuery(src,p,true)?.startsWith(src.indexOf("mix(x:")+"\t3\t"))throw Error("definition");
const original=readFileSync(path);
function reject(){
 let rejected=false;
 try{toggle(entry,15)}catch{rejected=true}
 if(!rejected)throw Error("stale cache");
}
writeFileSync(entry,src+" ");
reject();
writeFileSync(entry,src);
writeFileSync(path,original.subarray(0,31));
reject();
writeFileSync(path,original);
toggle(entry,15);
if(oxideRoute("/field",42)!==1664)throw Error("restore");
toggle();
console.log("reopen-ok");
