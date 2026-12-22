import {existsSync,readFileSync,writeFileSync} from "node:fs";
import http from "node:http";
const src="/sd/typed.ts";
function noOutput(){
 for(const name of ["typed","plain","app"])if(existsSync("/sd/"+name+".js"))throw Error("unexpected bundle");
}
noOutput();
let failed=false;
try{toggle("/sd/missing.ts",15)}catch{failed=true}
if(!failed)throw Error("accepted missing source");
console.log("missing-ok");
const expected={ping:42,f:4,num:1664,field:1664,method:1664,wrong:-7};
function run(k){
 const v=oxideRoute("/"+k,42);
 if(v!==expected[k])throw Error(k+" "+v);
 return v;
}
const server=http.createServer((req,res)=>res.end(String(run(req.url.slice(1)))));
await new Promise(resolve=>server.listen(8123,"127.0.0.1",resolve));
const now=()=>performance.now();
try{
 for(const on of [15,11,15]){
  const t=now();
  toggle(src,on);
  console.log("open",+on,now()-t);
  if(oxideRoute("/verify",0)!==1)throw Error("verify");
  console.log("verify-ok",on);
  for(const k in expected)run(k);
  for(const k of ["ping","f","num","field","method"]){
   const a=[];
   for(let j=0;j<11;j++){
    const start=now();
    for(let i=0;i<10;i++)run(k);
    a.push(Math.round((now()-start)*100));
   }
   console.log("direct",+on,k,a.join(","));
  }
  const times=[];
  for(let i=0;i<13;i++){
   const t=now();
   const r=await fetch("http://127.0.0.1:8123/method");
   if(await r.text()!=="1664")throw Error("http");
   if(i)times.push(Math.round((now()-t)*1000));
  }
  console.log("http",+on,"method",times.join(","));
  toggle();
 }
 noOutput();
 const file=src+".czc",data=readFileSync(file);
 if(data.toString("utf8",0,4)!=="CZC1")throw Error("format");
 const text=readFileSync(src,"utf8"),p=text.indexOf("m.mix(")+2;
 const hover=indexQuery(text,p,false),jump=indexQuery(text,p,true);
 console.log("index",JSON.stringify([p,hover,jump]));
 if(!hover?.includes("mix:")||!jump?.startsWith(text.indexOf("mix(x:")+"\t3\t"))throw Error("index");
 if(indexQuery(text+" ",p,false)!==null)throw Error("dirty");
 const path="/sd/h/preset/tiny.js",dep=readFileSync(path,"utf8");
 writeFileSync(path,dep+" ");
 if(indexQuery(text,p,false)!==null)throw Error("dependency");
 writeFileSync(path,dep);
 if(!indexQuery(text,p,false))throw Error("restored");
 data[data.length-1]^=1;writeFileSync(file,data);
 if(indexQuery(text,p,false)!==null)throw Error("corruption");
 toggle(src,15);if(run("method")!==1664)throw Error("rebuild");toggle();
 if(!indexQuery(text,p,false))throw Error("index rebuild");
 console.log("cache-done");
} finally {server.close()}
