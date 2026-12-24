import dns from "node:dns";
import {lookup, getServers} from "dns/promises";

async function test() {
    if (getServers().join() !== dns.getServers().join()) throw Error("servers");
    const host = await lookup("localhost");
    if (host.address !== "127.0.0.1" || host.family !== 4) throw Error("local");
    await new Promise<void>((ok,fail)=>dns.lookup("localhost",(err,addr,family)=>{
        if(err || addr!==host.address || family!==4) fail(Error("callback"));
        else ok();
    }));
    console.log("dns-ok");
}
test().catch(e=>{console.log("failed",String(e));throw e;});
