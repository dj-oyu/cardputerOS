import fs,{openAsBlob} from "node:fs";
import {readFile,writeFile,unlink,mkdtemp,rm} from "node:fs/promises";
import {pathToFileURL} from "node:url";
import {tmpdir} from "node:os";
import http from "node:http";
import {once} from "node:events";
const device=process.platform==="cardputeros";
const check=(v,key)=>{if(!v)throw Error("file blob "+key);};
const root=await mkdtemp((device?"/sd":tmpdir())+"/blob-");
const path=root+"/input";
try{
    check(fs.openAsBlob===openAsBlob,"exports");
    await writeFile(path,"abcdef");
    const blob=await openAsBlob(pathToFileURL(path),{type:"text/plain"});
    check(blob instanceof Blob && blob.size===6 && blob.type==="text/plain","metadata");
    check(await blob.slice(1,-1).text()==="bcde" && await blob.text()==="abcdef","slice");
    const bytes=await blob.bytes();
    bytes[0]=0;
    check(await new Response(blob).text()==="abcdef","independent");
    const prefix=Uint8Array.of(65);
    const joined=new File([prefix,blob.slice(2),"!"],"test.txt");
    prefix[0]=0;
    check(await joined.text()==="Acdef!" && await joined.slice(2,5).text()==="def","nested");
    const form=new FormData();
    form.append("piece",blob.slice(2),"data.txt");
    check(await form.get("piece").text()==="cdef","form");
    const server=http.createServer((req,res)=>{
        const parts=[];
        req.on("data",chunk=>parts.push(chunk));
        req.on("end",()=>{
            const data=Buffer.concat(parts);
            check(data.length===Number(req.headers["content-length"]),"content length");
            res.end(data);
        });
    });
    server.listen(0,"127.0.0.1");
    await once(server,"listening");
    const url="http://127.0.0.1:"+server.address().port;
    try{
        check(await (await fetch(url,{method:"POST",body:blob})).text()==="abcdef","upload");
        const wire=await (await fetch(url,{method:"POST",body:form})).text();
        check(wire.includes('filename="data.txt"') && wire.includes("\r\n\r\ncdef\r\n"),"multipart");
    }finally{server.close();}
    console.log("file-blob-core-ok");
    await writeFile(path,"changed-length");
    check((await blob.text().catch(e=>e)).name==="NotReadableError","stale");
    if(device){
        for(const target of [path,"/tmp/blob-replaced"]){
            await writeFile(target,"before");
            const old=await openAsBlob(target);
            await writeFile(target,"after!");
            check((await old.bytes().catch(e=>e)).name==="NotReadableError","same-size "+target);
            const out=root+"/out";
            await writeFile(out,"old");
            const result=await writeFile(out,old.stream()).catch(e=>e);
            check(result.name==="NotReadableError" && await readFile(out,"utf8")==="old","rollback");
            if(target!==path)await unlink(target);
        }
        await writeFile(path,Buffer.alloc(32769,97));
        const source=await openAsBlob(path);
        for(let i=0;i<12;i++){
            const reader=source.stream().getReader();
            check((await reader.read()).value[0]===97,"first block");
            await reader.cancel();
            reader.releaseLock();
        }
        await writeFile(path,"closed");
    }
}finally{await rm(root,{recursive:true,force:true});}
console.log("file-blob-ok");
