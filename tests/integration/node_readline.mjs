import rl,{createInterface} from "node:readline";
import api,{Readline} from "readline/promises";
import {Readable,PassThrough,Writable} from "node:stream";
import {createReadStream,promises as fs} from "node:fs";
import {tmpdir} from "node:os";
import {join} from "node:path";
function check(ok,key) { if (!ok) throw Error("readline "+key); }
check(rl.promises===api,"promises export");
const bytes=Buffer.from("日\r\n😀\n\rX\u2028Y\u2029終");
const input=Readable.from(Array.from(bytes,x=>Buffer.from([x])),{objectMode:false});
const r=createInterface({input,crlfDelay:Infinity});
const lines=[];
for await (const line of r) lines.push(line);
check(lines.join("|")==="日|😀||X|Y|終","line endings "+lines);
check(!input.listenerCount("data") && !input.listenerCount("end"),"cleanup");
const dir=await fs.mkdtemp(join(tmpdir(),"rl-"));
try {
    const path=join(dir,"input");
    await fs.writeFile(path,"a\n".repeat(4500)+"last");
    const file=createReadStream(path,{highWaterMark:8192});
    const reader=api.createInterface({input:file});
    let pauses=0;
    reader.on("pause",()=>pauses++);
    let n=0;
    for await (const line of reader) {
        check(line===(n===4500 ? "last" : "a"),"SD line "+n);
        if (++n%1000===0) await new Promise(resolve=>setImmediate(resolve));
    }
    check(n===4501,"SD count "+n);
    if (process.platform==="cardputeros") check(pauses>=3,"repeated pressure");
} finally { await fs.rm(dir,{recursive:true}); }

let screen="";
const output=new Writable({write(chunk,enc,cb){screen+=chunk.toString();cb();}});
const callback=createInterface(new PassThrough(),output);
callback.setPrompt("old");
let result;
callback.question("Q?",value=>{result=value;});
callback.write("答\n");
check(result==="答" && callback.getPrompt()==="old","callback");
callback.close();
const channel=new PassThrough();
const prompt=api.createInterface({input:channel,output});
const control=new AbortController();
const cancelled=prompt.question("cancel?",{signal:control.signal}).catch(e=>e);
control.abort("stop");
const err=await cancelled;
check(err.name==="AbortError" && err.cause==="stop","abort");
const answer=prompt.question("again?");
channel.write("ok\n");
check(await answer==="ok","answer");
prompt.close();
channel.destroy();
const batch=new Readline(output);
batch.cursorTo(5).rollback().cursorTo(1,2).moveCursor(-1,1).clearLine(0).clearScreenDown();
await batch.commit();
check(screen.includes("Q?") && screen.endsWith("\x1b[3;2H\x1b[1D\x1b[1B\x1b[2K\x1b[0J"),"cursor");
console.log("readline-ok");
