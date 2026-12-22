import {Readable,Writable,PassThrough} from "node:stream";
import {pipeline,finished} from "node:stream/promises";
import {gzipSync,createGunzip} from "node:zlib";
import {createReadStream,createWriteStream,promises as fs} from "node:fs";
import {tmpdir} from "node:os";
import {join} from "node:path";
function check(ok,key){if(!ok) throw Error("readable "+key);}
async function drain(stream,n) {
    const chunks=[];
    const ended=finished(stream);
    stream.on("readable",()=>{
        let chunk;
        while ((chunk=stream.read(n))!==null) chunks.push(chunk.toString());
    });
    await ended;
    return chunks;
}
{
    const input=new Readable({read(){}});
    const first=Buffer.from("first");
    input.push(first);
    const part=input.read(2);
    check(part.buffer===first.buffer && part.toString()==="fi" && input.readableLength===3,"slice");
    input.push(Buffer.from("second"));
    check(input.read(5).toString()==="rstse" && input.readableLength===4,"span");
    check(input.read(10)===null && input.readableLength===4,"incomplete");
    input.push(null);
    check(input.read(10).toString()==="cond","short eof");
    await finished(input);
    const objects=Readable.from([1,undefined,3]);
    check(objects.read(0)===null && objects.read(8)===1 && objects.read()===undefined &&
          objects.read()===3 && objects.read()===null,"sync items");
    await finished(objects);
}
{
    let calls=0,active=false;
    const input=new Readable({highWaterMark:2,read(size){
        check(!active && size>=2,"single outstanding read");
        active=true;
        const id=calls++;
        setImmediate(()=>{active=false;this.push(id<5 ? "ab" : null);});
    }});
    check(input.read(4)===null && input.read(4)===null && calls===1,"nonblocking");
    const chunks=await drain(input,4);
    check(chunks.join()==="abab,abab,ab" && calls===6,"readable events");
    const pass=new PassThrough();
    const copied=drain(pass,3);
    pass.write("first");
    pass.end("end");
    check((await copied).join()==="fir,ste,nd","transform events");
}
{
    const input=Readable.from(["one","two","three"]);
    check(input.read()==="one","read before iterate");
    const rest=[];
    for await (const value of input) rest.push(value);
    check(rest.join()==="two,three","iterate remainder");
    const reverse=Readable.from(["first","second","third"]);
    for await (const value of reverse.iterator({destroyOnReturn:false})) {
        check(value==="first","iterator first");
        break;
    }
    check((await drain(reverse)).join()==="second,third","read remainder");
}
{
    let generated=0,received=0,peak=0,active=false;
    const source=new Readable({highWaterMark:8192,read(size){
        check(size===8192 && !active,"overlap");
        if (generated===384) return this.push(null);
        active=true;
        setImmediate(()=>{
            active=false;
            const chunk=Buffer.alloc(size,generated++ & 255);
            const more=this.push(chunk);
            peak=Math.max(peak,this.readableLength);
            if (this.readableLength>=size) check(!more,"pressure");
        });
    }});
    const sink=new Writable({highWaterMark:1,write(chunk,enc,cb){
        check(chunk.length===8192 && chunk[8191]===(received++ & 255),"byte order");
        setImmediate(cb);
    }});
    await pipeline(source,sink);
    check(received===384 && peak<=8192 && source.readableEnded && !source.readableLength,"bounded");
}
{
    class Records extends Readable {
        n=0;
        _read() {
            if (this.n===6) return this.push(null);
            this.push(this.n++===2 ? undefined : this.n);
        }
    }
    for(const source of [new Records({objectMode:true,highWaterMark:1}),Readable.from([1,2,undefined,4,5,6])]){
        const list=[];
        for await(const item of source.iterator({destroyOnReturn:false})) { list.push(item); break; }
        check(!source.destroyed && source.readable,"keep");
        for await(const item of source) list.push(item);
        check(list.length===6 && list[2]===undefined && list.join()==="1,2,,4,5,6","resume");
    }
}
{
    const input=new Readable({read(){}});
    input.push("e697a5","hex");
    input.push(Uint8Array.of(33));
    input.push(null);
    let text="";
    for await(const chunk of input) text+=chunk.toString();
    check(text==="日!","preloaded");
    let calls=0;
    const empty=new Readable({read(){
        if (!calls++) this.push(Buffer.alloc(0));
        else { this.push("ok"); this.push(null); }
    }});
    let output="";
    for await(const chunk of empty) output+=chunk;
    check(calls===2 && output==="ok","empty push");
}
{
    let reads=0,closed=0;
    const controller=new AbortController();
    const source=new Readable({signal:controller.signal,read(){reads++;},
        destroy(err,done){closed++;setImmediate(()=>done(err));}});
    const result=finished(source).catch(e=>e);
    source.resume();
    await new Promise(resolve=>setImmediate(resolve));
    controller.abort("stop");
    const err=await result;
    check(reads===1 && closed===1 && err.code==="ABORT_ERR" && err.cause==="stop","abort");
}
{
    const input=new Readable({read(){}});
    check(input.readableEncoding===null,"binary");
    input.push(Buffer.from("A日"));
    check(input.read(1)[0]===65,"binary prefix");
    input.push(Buffer.from([0xe6]));
    check(input.setEncoding("utf-8")===input && input.readableEncoding==="utf8","encoding");
    check(input.readableLength===1 && input.read(1)==="日","queued decoding");
    input.push(Buffer.from([0x9c,0xac,0xf0]));
    input.push(null);
    check(input.read()==="本�","incomplete eof");
    await finished(input);
    const ended=new Readable({read(){}});
    ended.push(Buffer.from([0xf0,0x9f]));
    ended.push(null);
    check(ended.setEncoding("utf8").read()==="�","late decoding");
    await finished(ended);
}
{
    const data=Buffer.from("日😀本ab");
    const pieces=Array.from(data,byte=>Buffer.from([byte]));
    for (const encoding of ["utf8","hex","base64","base64url","latin1","utf16le"]) {
        let text="";
        for await (const part of Readable.from(pieces,{objectMode:false,encoding})) {
            check(typeof part==="string" && part.length,"decoded chunks");
            text+=part;
        }
        check(text===data.toString(encoding),"iterable "+encoding);
    }
    const pass=new PassThrough({encoding:"base64"});
    const complete=drain(pass,3);
    for (const chunk of pieces) pass.write(chunk);
    pass.end();
    check((await complete).join("")===data.toString("base64"),"pass through tail");
    const source=Readable.from(pieces,{objectMode:false}).setEncoding("utf8");
    check((await drain(source,2)).join("")==="日😀本ab","manual decoder");
    const web=Readable.fromWeb(new Response(data).body,{encoding:"utf8"});
    let value="";
    for await (const chunk of web) {check(typeof chunk==="string","web text");value+=chunk;}
    check(value==="日😀本ab","web");
    const strings=new Readable({read(){},encoding:"utf8",defaultEncoding:"hex"});
    strings.push("e697a5");
    strings.push("\udfff","utf8");
    strings.push(null);
    check(strings.read()==="日\udfff","already decoded");
    await finished(strings);
    const compressed=gzipSync("a".repeat(16383)+"日😀");
    let unpacked="";
    await pipeline(Readable.from([compressed]),createGunzip().setEncoding("utf8"),
        new Writable({objectMode:true,write(chunk,enc,done){
            check(typeof chunk==="string","gzip text");
            unpacked+=chunk;
            done();
        }}));
    check(unpacked==="a".repeat(16383)+"日😀","split gzip");
}
const dir=await fs.mkdtemp(join(tmpdir(),"push-"));
try {
    const path=join(dir,"out");
    await fs.writeFile(path,"abcdef");
    const manual=createReadStream(path,{highWaterMark:2});
    check(manual.read(3)===null,"no synchronous I/O");
    check((await drain(manual,3)).join()==="abc,def","file read");
    const encoded=createReadStream(path,{encoding:"utf8",highWaterMark:3});
    check((await drain(encoded,2)).join()==="ab,cd,ef","text read");
    let text="";
    const file=createReadStream(path,{highWaterMark:2});
    for await(const chunk of file.iterator({destroyOnReturn:false})){text+=chunk;break;}
    for await(const chunk of file) text+=chunk;
    check(text==="abcdef","resume file");
    const partial=createReadStream(path,{highWaterMark:2});
    for await (const chunk of partial.iterator({destroyOnReturn:false})) {
        check(chunk.toString()==="ab","file first");
        break;
    }
    check((await drain(partial,3)).join()==="cde,f","file remainder");
    if (process.platform==="cardputeros") {
        const failure=Error("failed read");
        let n=0;
        const source=new Readable({read(){
            if (!n++) this.push("partial");
            else setImmediate(()=>this.destroy(failure));
        }});
        const result=await pipeline(source,createWriteStream(path,{highWaterMark:1})).catch(e=>e);
        check(result===failure && await fs.readFile(path,"utf8")==="abcdef","rollback");
    }
} finally { await fs.rm(dir,{recursive:true}); }
console.log("readable-ok");
