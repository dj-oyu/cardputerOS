import {AsyncLocalStorage} from "node:async_hooks";
import http from "node:http";
const context=new AsyncLocalStorage();
const agent=new http.Agent({keepAlive:true});
const server=http.createServer((req,res)=>{
    const id=context.getStore();
    setImmediate(()=>res.end(id+":"+context.getStore()));
});
await new Promise(resolve=>context.run("server",()=>server.listen(0,"127.0.0.1",resolve)));
try {
    for (const id of ["a","b"]) {
        await context.run(id,()=>new Promise((resolve,reject)=>{
            const request=http.get({host:"127.0.0.1",port:server.address().port,agent},res=>{
                const start=context.getStore();
                let body="";
                res.on("data",part=>body+=part.toString());
                res.on("end",()=>setImmediate(()=>{
                    if (body!=="server:server" || start!==id || context.getStore()!==id ||
                        (id==="b" && !request.reusedSocket)) reject(Error("HTTP context "+body+" "+start+" "+id));
                    else resolve();
                }));
            });
            request.on("error",reject);
        }));
    }
} finally {
    agent.destroy();
    await new Promise(resolve=>server.close(resolve));
}
if (context.getStore()!==undefined) throw Error("outer");
console.log("context-http-ok");
