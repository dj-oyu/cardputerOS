import http from "node:http";
const routes=[["ping",42],["edit",2814],["num",1664],["field",1664],["method",1664],["f",4],["i",-7],["u",15]];
const offset=Number(process.argv[2] || 0);
const order=[0,1,5,2,4,3].map(i=>"ABCDEF"[(offset+i)%6]);
const server=http.createServer((req,res)=>res.end(String(oxideRoute(req.url,42))));
await new Promise((ok,no)=>{server.once("error",no);server.listen(8123,"127.0.0.1",ok)});
const now=()=>performance.now();
try {
  for(const variant of order){
    const t=now();
    toggle(variant,15);
    const open=Math.round((now()-t)*1000),direct=[],httpUs=[];
    for(const [name,value] of routes){
      const path="/"+name, n=name.length===1?8:128;
      for(let i=0;i<(n===8?3:16);i++)if(oxideRoute(path,42)!==value)throw Error(path);
      toggle(1);
      for(let i=0;i<n;i++)if(oxideRoute(path,42)!==value)throw Error(path);
      direct.push(Number(toggle(1).split(" ")[0])/n);
    }
    const mem=toggle(1);
    for(const [name,value] of routes.slice(0,5)){
      const a=[];
      for(let i=0;i<10;i++){
        const begin=now();
        const r=await fetch("http://127.0.0.1:8123/"+name);
        if(r.status!==200 || await r.text()!==String(value))throw Error(name);
        if(i)a.push(Math.round((now()-begin)*1000));
      }
      httpUs.push(a.sort((x,y)=>x-y)[4]);
    }
    if(oxideRoute("/wrong",42)!==-7 || oxideRoute("/verify",42)!==1)throw Error("guard");
    const end=toggle();
    if(!end.endsWith(" 0"))throw Error("leak");
    console.log("SIX",variant,open,direct.join(" "),httpUs.join(" "),mem,end);
  }
  console.log("six-ok",order.join(""));
} finally {await new Promise(ok=>server.close(ok));toggle()}
