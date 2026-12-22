import dc,{channel,Channel,tracingChannel,boundedChannel} from "node:diagnostics_channel";
import bare from "diagnostics_channel";
import http from "node:http";
const check=(ok,label)=>{ if (!ok) throw Error("diagnostics "+label); };
const key=Symbol("test"),c=channel(key);
check(dc===bare && c===dc.channel(key) && c instanceof Channel && !c.hasSubscribers,"identity");
let log=[];
const second=(msg,name)=>log.push(name===key ? msg : "bad");
const first=()=>{dc.unsubscribe(key,second);log.push("first");};
c.subscribe(first);
dc.subscribe(key,second);
check(dc.hasSubscribers(key) && c instanceof Channel,"active");
c.publish("second");
c.publish("lost");
check(log.join()==="first,second,first" && c.unsubscribe(first) && !dc.hasSubscribers(key),"snapshot");
const scope=boundedChannel("scope");
const order=[];
const sub={start:()=>order.push("start"),end:()=>order.push("end")};
scope.subscribe(sub);
scope.run({},()=>order.push("body"));
check(order.join()==="start,body,end" && scope.unsubscribe(sub),"bounded");
const store={withScope(data){
    order.push(data);
    return {[Symbol.dispose](){order.push("exit");}};
}};
c.bindStore(store,x=>x.value);
try {c.runStores({value:"enter"},()=>{throw Error("test");});} catch {}
check(c.unbindStore(store) && order.slice(-2).join()==="enter,exit","store");
const trace=tracingChannel("job");
const handlers={};
for(const k of ["start","end","asyncStart","asyncEnd","error"]) handlers[k]=()=>log.push(k);
trace.subscribe(handlers);
log=[];
const context={};
check(trace.traceSync(function(n){return this.x+n;},context,{x:4},2)===6 && context.result===6,"sync");
check(await trace.tracePromise(async()=>42)===42,"promise");
check(log.join()==="start,end,start,end,asyncStart,asyncEnd","trace "+log);
log=[];
const fault=new Error("reject");
check(await trace.tracePromise(async()=>{throw fault;}).catch(e=>e)===fault,"rejection");
check(log.join()==="start,end,error,asyncStart,asyncEnd","error "+log);
log=[];
trace.traceCallback((n,cb)=>cb(null,n),-1,{},null,7,(err,n)=>log.push(n));
check(log.join()==="start,asyncStart,7,asyncEnd,end" && trace.unsubscribe(handlers),"callback "+log);
const idle=Promise.resolve(1);
check(!trace.hasSubscribers && trace.tracePromise(()=>idle)===idle,"idle");
const events=[];
const names=["client.request.created","client.request.start","server.response.created","server.request.start",
             "server.response.finish","client.response.finish","client.request.error"].map(k=>"http."+k);
const record=(data,name)=>events.push([name,data]);
for (const name of names) dc.subscribe(name,record);
const server=http.createServer((req,res)=>res.end("yes"));
await new Promise(resolve=>server.listen(0,"127.0.0.1",resolve));
let request,response;
try {
    await new Promise((resolve,reject)=>{
        request=http.get({host:"127.0.0.1",port:server.address().port,agent:false},res=>{
            response=res;
            res.on("end",resolve);
            res.resume();
        }).on("error",reject);
    });
} finally { await new Promise(resolve=>server.close(resolve)); }
check(events.map(e=>e[0]).join()===names.slice(0,6).join(),"http "+events.map(e=>e[0]));
check(events[0][1].request===request && events[5][1].response===response &&
      events[3][1].server===server && events[3][1].socket===events[4][1].socket,"payloads");
events.length=0;
const err=await new Promise(resolve=>http.get("http://localhost/",{signal:AbortSignal.abort()}).on("error",resolve));
check(events.some(([name,msg])=>name===names[6] && msg.error===err),"client error");
for (const name of names) check(dc.unsubscribe(name,record),"detach");
console.log("diagnostics-ok");
