import consumers,{arrayBuffer,blob,buffer,bytes,json,text} from "node:stream/consumers";
import {Readable} from "node:stream";
import {Blob,File,Buffer} from "node:buffer";
function check(ok,key) { if (!ok) throw Error("consumers "+key); }
check(consumers.blob===blob && globalThis.Blob===Blob && globalThis.File===File,"exports");
const source=Uint8Array.of(255,65,66,67,255);
const b=new Blob(["日",new DataView(source.buffer,1,3)],{type:"Text/Plain"});
source.fill(0);
check(b.size===6 && b.type==="text/plain" && await b.text()==="日ABC","snapshot");
const tail=b.slice(-3,-1,"TEXT/CUSTOM");
check(tail.size===2 && await tail.text()==="AB" && tail.type==="text/custom","slice");
check(b.slice(4,1).size===0 && b.slice(0,1,"bad\n").type==="","limits");
const file=new File([tail,"C"],"data.txt",{lastModified:12345});
check(file instanceof Blob && file.name==="data.txt" && file.lastModified===12345,"file");
new Uint8Array(await file.arrayBuffer()).fill(0);
(await file.bytes()).fill(0);
check(await file.text()==="ABC","immutable");
const reader=file.stream().getReader();
const first=await reader.read();
first.value.fill(0);
await reader.cancel();
check(await text(file.stream())==="ABC","stream isolation");
const response=new Response(b);
const received=await response.blob();
check(received.type===b.type && await received.text()==="日ABC" && response.bodyUsed,"response");
let failed=false;
try { await response.blob(); } catch (e) { failed=e instanceof TypeError; }
check(failed,"single consume");
const split=Buffer.from('{"value":"日🙂"}');
const input=()=>Readable.from(Array.from(split,c=>Uint8Array.of(c)));
check((await json(input())).value==="日🙂","json split");
check(await text([Uint8Array.of(0xf0,0x9f)])==="�","decoder finish");
check((await buffer(input())).equals(split),"buffer");
const binary=await bytes(input());
check(binary instanceof Uint8Array && !Buffer.isBuffer(binary) && Buffer.from(binary).equals(split),"bytes");
check(Buffer.from(await arrayBuffer(input())).equals(split),"arrayBuffer");
check(await (await blob(Readable.from(["a",tail,"b"]))).text()==="aABb","blob");
check((await bytes([])).length===0,"empty");
const failure=Error("source failure");
async function* broken() { yield "partial"; throw failure; }
for (const fn of [text,json,blob,bytes,arrayBuffer,buffer]) {
    const err=await fn(broken()).catch(e=>e);
    check(err===failure,"original failure");
}
if (process.platform==="cardputeros") {
    const {writeFile,readFile,unlink}=await import("node:fs/promises");
    const dst="/sd/consumer.bin";
    const big=new Blob([Buffer.alloc(150000,65),"end"]);
    await writeFile(dst,big.stream());
    const saved=await readFile(dst);
    check(saved.length===big.size && saved[149999]===65 && saved.toString("ascii",150000)==="end","sd");
    await unlink(dst);
}
{
const form=new FormData();
form.append("a","old"); form.append("b","é\n東"); form.append("a","second");
check(form.getAll("a").join()==="old,second","duplicate");
form.set("a","new");
form.append("file",new Blob([new Uint8Array([0,255,13,10])]),"a;b.txt");
form.append("remove",""); form.delete("remove");
check([...form.keys()].join()==="a,b,file" && form.get("remove")===null,"order");
const snapshot=new Response(form);
form.delete("file");
const received=await snapshot.formData();
const filePart=received.get("file");
check(filePart instanceof File && filePart.name==="a;b.txt" && (await filePart.bytes())[1]===255,"file");
check(received.get("b")==="é\r\n東" && received.get("a")==="new","newline");
const encoded=new Response(new URLSearchParams("q=a+b&q=%E6%9D%B1"));
check((await encoded.formData()).getAll("q").join()==="a b,東","urlencoded");
const opts={headers:{"content-type":'multipart/form-data; boundary="xyz"'}};
const wire='--xyz\r\nContent-Disposition: form-data; name="a"\r\n\r\nx\r\n--xyzX\r\ny';
if (process.platform==="cardputeros") {
    check((await new Response(wire+"\r\n--xyz--",opts).formData()).get("a")==="x\r\n--xyzX\r\ny","false boundary");
}
for (const bad of [new Response(wire,opts),new Response("no") ,snapshot]) {
    let rejected=false;
    try { await bad.formData(); } catch(e) { rejected=e instanceof TypeError; }
    check(rejected,"bad form");
}
}
console.log("consumers-ok");
