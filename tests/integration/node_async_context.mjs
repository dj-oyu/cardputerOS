import hooks,{AsyncLocalStorage as Storage} from "node:async_hooks";
import {channel} from "node:diagnostics_channel";
import {readFile} from "node:fs";
import {readFile as read} from "node:fs/promises";
import {tmpdir} from "node:os";
import {join} from "node:path";
import {writeFile,unlink} from "node:fs/promises";
const local=new Storage({name:"request",defaultValue:"base"});
const other=new Storage();
function check(ok,where){if(!ok) throw Error("context "+where+" "+local.getStore());}
check(hooks.AsyncLocalStorage===Storage && local.name==="request","identity");
const path=join(tmpdir(),"context-"+Date.now());
await writeFile(path,"value");
try {
    let settle,reject;
    const shared=new Promise(resolve=>settle=resolve);
    const failed=new Promise((_,bad)=>reject=bad);
    const work=["a","b"].map(id=>local.run(id,async()=>{
        const expect=where=>check(local.getStore()===id,where+" "+id);
        const reaction=shared.then(()=>expect("then"));
        const rejected=failed.catch(()=>expect("catch"));
        await shared;
        expect("await");
        await Promise.all([reaction,rejected]);
        expect("all");
        await Promise.resolve({then(resolve){expect("thenable");resolve();}});
        for(const schedule of [queueMicrotask,process.nextTick,setImmediate,setTimeout])
            await new Promise(resolve=>schedule(()=>{expect("callback");resolve();}));
        await new Promise(resolve=>readFile(path,"utf8",(err,v)=>{
            expect("read callback");check(!err && v==="value","data");resolve();
        }));
        check(await read(path,"utf8")==="value","file");
        expect("read promise");
        try {local.run("nested",()=>{throw Error("nested");});} catch {}
        expect("throw");
        check(local.exit(()=>local.getStore())===undefined,"exit");
        return [Storage.bind(function(n){return this.key+n+local.getStore();}),Storage.snapshot()];
    }));
    local.run("resolver",()=>{settle();reject(Error("expected"));});
    const [[bound],[,snapshot]]=await Promise.all(work);
    check(bound.call({key:"k"},2)==="k2a" && snapshot(()=>local.getStore())==="b","bound");
    check(local.getStore()==="base","restore");
    const c=channel("test.ctx");
    c.bindStore(local,x=>x.id);
    const value=await c.runStores({id:"store"},async()=>{await 1;return local.getStore();});
    check(value==="store" && c.unbindStore(local),"diagnostics");
    {
        using scope=local.withScope("scope");
        await other.run(7,async()=>{await 0;check(local.getStore()==="scope" && other.getStore()===7,"scope");});
    }
    check(local.getStore()==="base" && other.getStore()===undefined,"dispose");
    local.enterWith("entered");
    await 1;
    check(local.getStore()==="entered","enter");
    local.disable();
    check(local.getStore()==="base","disable");
    for(let i=0;i<128;i++){
        const cycle={};
        other.run(cycle,()=>{cycle.promise=new Promise(()=>{});cycle.promise.then(()=>{});});
    }
} finally {await unlink(path);}
console.log("async-context-ok");
